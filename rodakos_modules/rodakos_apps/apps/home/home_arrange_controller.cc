#include "apps/home/home_arrange_controller.h"

#include "apps/home/home_collection_modal.h"
#include "apps/home/home_icon_style.h"
#include "phone_os/phone_app_registry.h"
#include "phone_ui/phone_components.h"
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "phone_ui/rodakos_theme.h"

#include <esp_log.h>
#include <esp_random.h>

#include <algorithm>
#include <utility>

namespace rodakos {
namespace {

constexpr const char* TAG = "HomeArrange";

const char* LayoutSaveFailureText(HomeLayoutSaveStatus status) {
    switch (status) {
        case HomeLayoutSaveStatus::kConflict:
        case HomeLayoutSaveStatus::kStaleRevision:
            return "Layout changed. Reopen Home.";
        case HomeLayoutSaveStatus::kCompareError:
            return "Cannot verify saved layout. Editing locked.";
        case HomeLayoutSaveStatus::kWriteUncertain:
        case HomeLayoutSaveStatus::kCommitError:
            return "Save result uncertain. Editing locked.";
        case HomeLayoutSaveStatus::kReadOnly:
        case HomeLayoutSaveStatus::kRevisionOverflow:
            return "Layout is read-only.";
        case HomeLayoutSaveStatus::kTooLarge:
            return "Layout is too large.";
        default:
            return "Layout not saved.";
    }
}

void SetButtonEnabled(lv_obj_t* button, bool enabled) {
    if (button == nullptr) {
        return;
    }
    if (enabled) {
        lv_obj_remove_state(button, LV_STATE_DISABLED);
        lv_obj_set_style_opa(button, LV_OPA_COVER, 0);
    } else {
        lv_obj_add_state(button, LV_STATE_DISABLED);
        lv_obj_set_style_opa(button, static_cast<lv_opa_t>(96), 0);
    }
}

void BindButton(const HomeArrangeController::Host& host,
                lv_obj_t* object,
                HomeArrangeAction action,
                std::string id = {}) {
    if (host.bind_action != nullptr) {
        host.bind_action(host.context, object, action, std::move(id));
    }
}

}  // namespace

void HomeArrangeController::Open(const Host& host, const HomeLayoutEditTarget& target) {
    if (!host.write_allowed || !host.store_write_allowed ||
        host.live_layout == nullptr || host.live_projection == nullptr) {
        if (host.ui != nullptr) {
            host.ui->ShowToastUnlocked("Home layout is read-only.");
        }
        return;
    }

    std::optional<HomeRootItemKey> focus;
    if (target.kind == HomeLayoutEditTargetKind::kRootItem) {
        if (!FindHomeManagedRootItem(*host.live_projection, target.root_item).has_value()) {
            ESP_LOGW(TAG, "Cannot edit unmanaged Home item: %s", target.root_item.id.c_str());
            return;
        }
        focus = target.root_item;
    } else {
        const HomeRootItemKey folder{HomeLayoutItemType::kFolder, target.folder_id};
        const auto folder_index = FindHomeManagedRootItem(*host.live_projection, folder);
        if (!folder_index.has_value()) {
            ESP_LOGW(TAG, "Cannot edit a member of unmanaged Home folder: %s",
                     target.folder_id.c_str());
            return;
        }
        const auto& folder_item = host.live_projection->managed_items[*folder_index];
        if (std::find(folder_item.apps.begin(), folder_item.apps.end(), target.app_id) ==
            folder_item.apps.end()) {
            ESP_LOGW(TAG, "Cannot edit missing Home folder member: %s", target.app_id.c_str());
            return;
        }
        focus = folder;
    }

    editing_target_ = target;
    editor_focus_item_ = std::move(focus);
    draft_layout_ = *host.live_layout;
    editor_page_ = HomeArrangePage::kOverview;
    editor_error_status_.reset();
    editor_action_error_.clear();
    editor_locked_ = false;
    CreateUi(host);
}

void HomeArrangeController::RestoreIfOpen(const Host& host) {
    if (HasTarget() && ValidateHomeLayout(draft_layout_) == HomeLayoutValidationStatus::kOk) {
        CreateUi(host);
    }
}

void HomeArrangeController::OpenPage(const Host& host, HomeArrangePage page) {
    editor_page_ = page;
    CreateUi(host);
}

void HomeArrangeController::CreateUi(const Host& host) {
    if (host.body == nullptr || host.tileview == nullptr || !HasTarget()) {
        return;
    }
    bool target_exists = false;
    if (editing_target_->kind == HomeLayoutEditTargetKind::kRootItem) {
        target_exists = FindHomeRootItem(draft_layout_, editing_target_->root_item).has_value();
    } else {
        const HomeRootItemKey folder{HomeLayoutItemType::kFolder, editing_target_->folder_id};
        const auto folder_index = FindHomeRootItem(draft_layout_, folder);
        if (folder_index.has_value()) {
            const auto& members = draft_layout_.items[*folder_index].apps;
            target_exists =
                std::find(members.begin(), members.end(), editing_target_->app_id) != members.end();
        }
    }
    if (!target_exists) {
        ESP_LOGE(TAG, "Home edit target disappeared");
        if (host.ui != nullptr) {
            host.ui->ShowToastUnlocked("Home item is no longer available.");
        }
        Close(host);
        return;
    }
    if (layout_editor_ != nullptr && lv_obj_is_valid(layout_editor_)) {
        lv_obj_delete(layout_editor_);
    }
    ResetUiPointers();

    layout_editor_ = lv_obj_create(host.body);
    lv_obj_remove_style_all(layout_editor_);
    lv_obj_set_size(layout_editor_, LV_PCT(100), LV_PCT(100));
    lv_obj_align(layout_editor_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(layout_editor_, rodakos_theme_bg_primary(), 0);
    lv_obj_set_style_bg_opa(layout_editor_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(layout_editor_, LV_OBJ_FLAG_SCROLLABLE);

    switch (editor_page_) {
        case HomeArrangePage::kOverview:
            CreateOverviewUi(host);
            break;
        case HomeArrangePage::kDestination:
            CreateDestinationUi(host);
            break;
        case HomeArrangePage::kDissolveConfirm:
            CreateDissolveUi(host);
            break;
    }

    lv_obj_add_flag(host.tileview, LV_OBJ_FLAG_HIDDEN);
    if (host.collection_modal != nullptr) {
        host.collection_modal->Hide();
    }
    if (host.page_indicator != nullptr) {
        lv_obj_add_flag(host.page_indicator, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_move_foreground(layout_editor_);
    UpdateUi(host);
}

void HomeArrangeController::CreateOverviewUi(const Host& host) {
    if (!HasTarget() || layout_editor_ == nullptr) {
        return;
    }

    const HomeLayoutItem* item = nullptr;
    HomeLayoutItem member_item;
    if (editing_target_->kind == HomeLayoutEditTargetKind::kRootItem) {
        const auto index = FindHomeRootItem(draft_layout_, editing_target_->root_item);
        if (index.has_value()) {
            item = &draft_layout_.items[*index];
        }
    } else {
        const HomeRootItemKey folder{HomeLayoutItemType::kFolder, editing_target_->folder_id};
        const auto folder_index = FindHomeRootItem(draft_layout_, folder);
        if (folder_index.has_value()) {
            const auto& members = draft_layout_.items[*folder_index].apps;
            if (std::find(members.begin(), members.end(), editing_target_->app_id) !=
                members.end()) {
                member_item = HomeLayoutItem::App(editing_target_->app_id);
                item = &member_item;
            }
        }
    }
    if (item == nullptr) {
        return;
    }

    auto* toolbar = lv_obj_create(layout_editor_);
    lv_obj_remove_style_all(toolbar);
    lv_obj_set_size(toolbar, LV_PCT(100), 40);
    lv_obj_align(toolbar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(toolbar, LV_OBJ_FLAG_SCROLLABLE);

    auto* cancel = RodakosCreateHeaderIconButton(toolbar, ICON_CLOSE);
    lv_obj_set_size(cancel, 44, 40);
    lv_obj_align(cancel, LV_ALIGN_LEFT_MID, 4, 0);
    BindButton(host, cancel, HomeArrangeAction::kCancelEditing);

    auto* mode_title = lv_label_create(toolbar);
    lv_label_set_text(mode_title, "Arrange");
    lv_obj_set_style_text_color(mode_title, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(mode_title, &phone_font_14, 0);
    lv_obj_center(mode_title);

    editor_done_button_ = RodakosCreateHeaderIconButton(toolbar, ICON_CHECK);
    lv_obj_set_size(editor_done_button_, 44, 40);
    lv_obj_align(editor_done_button_, LV_ALIGN_RIGHT_MID, -4, 0);
    BindButton(host, editor_done_button_, HomeArrangeAction::kSaveEditing);

    auto* icon_bg = lv_obj_create(layout_editor_);
    lv_obj_remove_style_all(icon_bg);
    lv_obj_set_pos(icon_bg, 16, 42);
    lv_obj_set_size(icon_bg, 40, 40);
    lv_obj_set_style_radius(icon_bg, 12, 0);
    if (item->type == HomeLayoutItemType::kApp) {
        const PhoneAppDescriptor* descriptor =
            host.registry != nullptr ? host.registry->FindById(item->id) : nullptr;
        SetHomeIconGradientStyle(
            icon_bg, HomeIconGradient(rodakos_theme_icon_color(HomeIconSlot(descriptor))));
    } else {
        lv_obj_set_style_bg_color(icon_bg, rodakos_theme_bg_tertiary(), 0);
    }
    lv_obj_set_style_bg_opa(icon_bg, LV_OPA_COVER, 0);
    lv_obj_clear_flag(icon_bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(icon_bg, LV_OBJ_FLAG_SCROLLABLE);

    std::string item_title =
        item->type == HomeLayoutItemType::kApp ? item->id : item->name;
    std::string item_type = item->type == HomeLayoutItemType::kFolder
                                ? "Folder"
                            : editing_target_->kind == HomeLayoutEditTargetKind::kFolderApp
                                ? "Folder App"
                                : "App";
    if (item->type == HomeLayoutItemType::kApp && host.registry != nullptr) {
        const auto apps = host.registry->ListHomeApps();
        const auto descriptor = std::find_if(
            apps.begin(), apps.end(), [&](const PhoneAppDescriptor* app) {
                return app != nullptr && app->id == item->id;
            });
        if (descriptor != apps.end()) {
            item_title = (*descriptor)->title;
            auto* icon = lv_label_create(icon_bg);
            lv_label_set_text(icon, (*descriptor)->icon.c_str());
            lv_obj_set_style_text_color(icon, lv_color_white(), 0);
            lv_obj_set_style_text_font(icon, PhoneIconFont(), 0);
            lv_obj_center(icon);
        }
    } else {
        const size_t preview_count = std::min<size_t>(item->apps.size(), 4);
        for (size_t preview_index = 0; preview_index < preview_count; ++preview_index) {
            auto* preview = lv_obj_create(icon_bg);
            lv_obj_remove_style_all(preview);
            lv_obj_set_size(preview, 12, 12);
            const lv_coord_t x = preview_index % 2 == 0 ? -7 : 7;
            const lv_coord_t y = preview_index < 2 ? -7 : 7;
            lv_obj_align(preview, LV_ALIGN_CENTER, x, y);
            lv_obj_set_style_radius(preview, 3, 0);
            const PhoneAppDescriptor* descriptor =
                host.registry != nullptr ? host.registry->FindById(item->apps[preview_index])
                                         : nullptr;
            lv_obj_set_style_bg_color(
                preview, rodakos_theme_icon_color(HomeIconSlot(descriptor)), 0);
            lv_obj_set_style_bg_opa(preview, LV_OPA_COVER, 0);
            lv_obj_clear_flag(preview, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(preview, LV_OBJ_FLAG_SCROLLABLE);
        }
    }

    auto* item_label = lv_label_create(layout_editor_);
    lv_label_set_text(item_label, item_title.c_str());
    lv_obj_set_pos(item_label, 68, 43);
    lv_obj_set_width(item_label, 226);
    lv_label_set_long_mode(item_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(item_label, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(item_label, &phone_font_14, 0);

    auto* type_label = lv_label_create(layout_editor_);
    lv_label_set_text(type_label, item_type.c_str());
    lv_obj_set_pos(type_label, 68, 65);
    lv_obj_set_style_text_color(type_label, rodakos_theme_text_tertiary(), 0);
    lv_obj_set_style_text_font(type_label, &phone_font_12, 0);

    editor_position_label_ = lv_label_create(layout_editor_);
    lv_obj_set_width(editor_position_label_, 86);
    lv_obj_set_pos(editor_position_label_, 208, 65);
    lv_obj_set_style_text_align(editor_position_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(editor_position_label_, rodakos_theme_text_secondary(), 0);
    lv_obj_set_style_text_font(editor_position_label_, &phone_font_12, 0);

    auto create_button = [&](lv_coord_t x, lv_coord_t y, lv_coord_t width,
                             lv_coord_t height, const char* text,
                             HomeArrangeAction action, bool destructive = false) {
        auto* button = lv_btn_create(layout_editor_);
        lv_obj_remove_style_all(button);
        lv_obj_set_pos(button, x, y);
        lv_obj_set_size(button, width, height);
        lv_obj_set_style_radius(button, 6, 0);
        lv_obj_set_style_bg_color(
            button, destructive ? rodakos_theme_error() : rodakos_theme_bg_secondary(), 0);
        lv_obj_set_style_bg_color(button, rodakos_theme_secondary(), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
        BindButton(host, button, action);
        auto* label = lv_label_create(button);
        lv_label_set_text(label, text);
        lv_obj_set_style_text_color(
            label, destructive ? lv_color_white() : rodakos_theme_text_primary(), 0);
        lv_obj_set_style_text_font(
            label,
            action == HomeArrangeAction::kMovePrevious || action == HomeArrangeAction::kMoveNext
                ? PhoneIconFont()
                : &phone_font_12,
            0);
        lv_obj_center(label);
        return button;
    };

    editor_previous_button_ = create_button(
        16, 86, 136, 42, ICON_ARROW_LEFT, HomeArrangeAction::kMovePrevious);
    editor_next_button_ = create_button(
        168, 86, 136, 42, ICON_ARROW_RIGHT, HomeArrangeAction::kMoveNext);

    if (editing_target_->kind == HomeLayoutEditTargetKind::kFolderApp) {
        editor_primary_action_ = create_button(
            16, 132, 136, 40, "Folder...", HomeArrangeAction::kOpenDestination);
        editor_secondary_action_ = create_button(
            168, 132, 136, 40, "Move out", HomeArrangeAction::kMoveOut);
    } else if (item->type == HomeLayoutItemType::kFolder) {
        editor_primary_action_ = create_button(
            16, 132, 136, 40, "Rename", HomeArrangeAction::kRenameFolder);
        editor_secondary_action_ = create_button(
            168, 132, 136, 40, "Dissolve", HomeArrangeAction::kOpenDissolveConfirm, true);
    } else {
        editor_primary_action_ = create_button(
            16, 132, 288, 40, "Folder...", HomeArrangeAction::kOpenDestination);
    }

    editor_error_label_ = lv_label_create(layout_editor_);
    lv_label_set_text(editor_error_label_, "");
    lv_obj_set_size(editor_error_label_, 296, 16);
    lv_obj_align(editor_error_label_, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_label_set_long_mode(editor_error_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(editor_error_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(editor_error_label_, rodakos_theme_error(), 0);
    lv_obj_set_style_text_font(editor_error_label_, &phone_font_12, 0);
}

void HomeArrangeController::CreateDestinationUi(const Host& host) {
    if (!HasTarget() || layout_editor_ == nullptr) {
        return;
    }
    auto* toolbar = lv_obj_create(layout_editor_);
    lv_obj_remove_style_all(toolbar);
    lv_obj_set_size(toolbar, LV_PCT(100), 40);
    lv_obj_align(toolbar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(toolbar, LV_OBJ_FLAG_SCROLLABLE);

    auto* back = RodakosCreateHeaderIconButton(toolbar, ICON_ARROW_LEFT);
    lv_obj_set_size(back, 44, 40);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 4, 0);
    BindButton(host, back, HomeArrangeAction::kCloseEditorSubview);

    auto* title = lv_label_create(toolbar);
    lv_label_set_text(title, "Choose Folder");
    lv_obj_set_style_text_color(title, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(title, &phone_font_14, 0);
    lv_obj_center(title);

    auto* list = lv_obj_create(layout_editor_);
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

    auto add_row = [&](const std::string& id, const std::string& label,
                       const std::string& detail, HomeArrangeAction action) {
        auto* row = lv_btn_create(list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 300, 44);
        lv_obj_set_style_radius(row, 6, 0);
        lv_obj_set_style_bg_color(row, rodakos_theme_bg_secondary(), 0);
        lv_obj_set_style_bg_color(row, rodakos_theme_secondary(), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        BindButton(host, row, action, id);
        auto* name = lv_label_create(row);
        lv_label_set_text(name, label.c_str());
        lv_obj_set_width(name, 214);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(name, rodakos_theme_text_primary(), 0);
        lv_obj_set_style_text_font(name, &phone_font_14, 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 12, 0);
        auto* count = lv_label_create(row);
        lv_label_set_text(count, detail.c_str());
        lv_obj_set_style_text_color(count, rodakos_theme_text_tertiary(), 0);
        lv_obj_set_style_text_font(count, &phone_font_12, 0);
        lv_obj_align(count, LV_ALIGN_RIGHT_MID, -12, 0);
    };

    size_t option_count = 0;
    if (editing_target_->kind == HomeLayoutEditTargetKind::kRootItem &&
        editing_target_->root_item.type == HomeLayoutItemType::kApp) {
        add_row({}, "New Folder", "+", HomeArrangeAction::kCreateFolder);
        ++option_count;
    }
    const auto projection = ProjectHomeLayout(draft_layout_);
    for (const auto& item : projection.managed_items) {
        if (item.type != HomeLayoutItemType::kFolder ||
            item.apps.size() >= kHomeFolderMaxApps ||
            (editing_target_->kind == HomeLayoutEditTargetKind::kFolderApp &&
             item.id == editing_target_->folder_id)) {
            continue;
        }
        add_row(item.id, item.name, std::to_string(item.apps.size()) + "/12",
                HomeArrangeAction::kSelectDestination);
        ++option_count;
    }
    if (option_count == 0) {
        auto* empty = lv_label_create(list);
        lv_label_set_text(empty, "No available folders");
        lv_obj_set_width(empty, 300);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(empty, rodakos_theme_text_tertiary(), 0);
        lv_obj_set_style_text_font(empty, &phone_font_12, 0);
    }
}

void HomeArrangeController::CreateDissolveUi(const Host& host) {
    if (!HasTarget() || layout_editor_ == nullptr ||
        editing_target_->kind != HomeLayoutEditTargetKind::kRootItem ||
        editing_target_->root_item.type != HomeLayoutItemType::kFolder) {
        editor_page_ = HomeArrangePage::kOverview;
        return;
    }
    const auto folder_index = FindHomeRootItem(draft_layout_, editing_target_->root_item);
    if (!folder_index.has_value()) {
        return;
    }

    auto* toolbar = lv_obj_create(layout_editor_);
    lv_obj_remove_style_all(toolbar);
    lv_obj_set_size(toolbar, LV_PCT(100), 40);
    lv_obj_align(toolbar, LV_ALIGN_TOP_MID, 0, 0);
    auto* back = RodakosCreateHeaderIconButton(toolbar, ICON_ARROW_LEFT);
    lv_obj_set_size(back, 44, 40);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 4, 0);
    BindButton(host, back, HomeArrangeAction::kCloseEditorSubview);
    auto* title = lv_label_create(toolbar);
    lv_label_set_text(title, "Dissolve Folder");
    lv_obj_set_style_text_color(title, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(title, &phone_font_14, 0);
    lv_obj_center(title);

    auto* message = lv_label_create(layout_editor_);
    const std::string text = "Move " +
                             std::to_string(draft_layout_.items[*folder_index].apps.size()) +
                             " apps to Home?";
    lv_label_set_text(message, text.c_str());
    lv_obj_set_width(message, 288);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(message, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(message, &phone_font_14, 0);
    lv_obj_align(message, LV_ALIGN_TOP_MID, 0, 58);

    auto create_button = [&](lv_coord_t x, const char* label, HomeArrangeAction action,
                             lv_color_t color) {
        auto* button = lv_btn_create(layout_editor_);
        lv_obj_remove_style_all(button);
        lv_obj_set_pos(button, x, 108);
        lv_obj_set_size(button, 136, 44);
        lv_obj_set_style_radius(button, 6, 0);
        lv_obj_set_style_bg_color(button, color, 0);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
        BindButton(host, button, action);
        auto* text_label = lv_label_create(button);
        lv_label_set_text(text_label, label);
        lv_obj_set_style_text_color(
            text_label,
            action == HomeArrangeAction::kConfirmDissolve
                ? lv_color_white()
                : rodakos_theme_text_primary(),
            0);
        lv_obj_set_style_text_font(text_label, &phone_font_12, 0);
        lv_obj_center(text_label);
    };
    create_button(16, "Back", HomeArrangeAction::kCloseEditorSubview,
                  rodakos_theme_bg_secondary());
    create_button(168, "Dissolve", HomeArrangeAction::kConfirmDissolve,
                  rodakos_theme_error());
}

void HomeArrangeController::Close(const Host& host) {
    CloseFolderNameDialog();
    if (layout_editor_ != nullptr && lv_obj_is_valid(layout_editor_)) {
        lv_obj_delete(layout_editor_);
    }
    ResetUiPointers();
    if (host.collection_modal != nullptr && host.collection_modal->ShowIfValid()) {
        if (host.tileview != nullptr) {
            lv_obj_add_flag(host.tileview, LV_OBJ_FLAG_HIDDEN);
        }
        if (host.page_indicator != nullptr) {
            lv_obj_add_flag(host.page_indicator, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        if (host.tileview != nullptr) {
            lv_obj_remove_flag(host.tileview, LV_OBJ_FLAG_HIDDEN);
        }
        if (host.page_indicator != nullptr) {
            lv_obj_remove_flag(host.page_indicator, LV_OBJ_FLAG_HIDDEN);
        }
    }
    ClearSessionState();
}

void HomeArrangeController::ResetUiPointers() {
    layout_editor_ = nullptr;
    editor_position_label_ = nullptr;
    editor_error_label_ = nullptr;
    editor_previous_button_ = nullptr;
    editor_next_button_ = nullptr;
    editor_done_button_ = nullptr;
    editor_primary_action_ = nullptr;
    editor_secondary_action_ = nullptr;
}

void HomeArrangeController::ClearSessionState() {
    editing_target_.reset();
    editor_focus_item_.reset();
    editor_error_status_.reset();
    editor_action_error_.clear();
    editor_page_ = HomeArrangePage::kOverview;
    draft_layout_ = {};
    editor_locked_ = false;
}

void HomeArrangeController::ResetAll() {
    ClearSessionState();
    folder_name_mode_ = HomeFolderNameMode::kNone;
}

void HomeArrangeController::MoveDraft(const Host& host, HomeMoveDirection direction) {
    if (!HasTarget() || host.action_pending || editor_locked_ || !host.write_allowed) {
        return;
    }

    HomeLayoutEditResult moved;
    if (editing_target_->kind == HomeLayoutEditTargetKind::kRootItem) {
        moved = MoveHomeManagedRootItem(draft_layout_, editing_target_->root_item, direction);
    } else {
        moved = MoveHomeFolderApp(
            draft_layout_, {HomeLayoutItemType::kFolder, editing_target_->folder_id},
            editing_target_->app_id, direction);
    }
    if (moved.status != HomeLayoutEditStatus::kApplied || !moved.candidate.has_value()) {
        return;
    }
    draft_layout_ = std::move(*moved.candidate);
    editor_error_status_.reset();
    editor_action_error_.clear();
    UpdateUi(host);
}

void HomeArrangeController::MoveDraftToFolder(const Host& host, const std::string& folder_id) {
    if (!HasTarget() || editor_locked_ || !host.write_allowed) {
        return;
    }
    const HomeRootItemKey destination{HomeLayoutItemType::kFolder, folder_id};
    if (!FindHomeManagedRootItem(ProjectHomeLayout(draft_layout_), destination).has_value()) {
        SetActionError(host, "Folder is no longer available.");
        return;
    }

    HomeLayoutEditResult moved;
    std::string app_id;
    if (editing_target_->kind == HomeLayoutEditTargetKind::kRootItem &&
        editing_target_->root_item.type == HomeLayoutItemType::kApp) {
        app_id = editing_target_->root_item.id;
        moved = MoveHomeRootAppIntoFolder(draft_layout_, editing_target_->root_item, destination);
    } else if (editing_target_->kind == HomeLayoutEditTargetKind::kFolderApp) {
        app_id = editing_target_->app_id;
        moved = MoveHomeFolderAppIntoFolder(
            draft_layout_, {HomeLayoutItemType::kFolder, editing_target_->folder_id},
            app_id, destination);
    } else {
        SetActionError(host, "Action unavailable.");
        return;
    }
    if (moved.status == HomeLayoutEditStatus::kFolderFull) {
        SetActionError(host, "Folder is full.");
        return;
    }
    if (moved.status != HomeLayoutEditStatus::kApplied || !moved.candidate.has_value()) {
        SetActionError(host, "Could not move app.");
        return;
    }

    draft_layout_ = std::move(*moved.candidate);
    editing_target_ = HomeLayoutEditTarget{
        .kind = HomeLayoutEditTargetKind::kFolderApp,
        .root_item = {},
        .folder_id = folder_id,
        .app_id = std::move(app_id),
    };
    editor_focus_item_ = destination;
    editor_page_ = HomeArrangePage::kOverview;
    editor_error_status_.reset();
    editor_action_error_.clear();
    CreateUi(host);
}

void HomeArrangeController::MoveDraftOut(const Host& host) {
    if (!HasTarget() || editing_target_->kind != HomeLayoutEditTargetKind::kFolderApp ||
        editor_locked_ || !host.write_allowed) {
        return;
    }
    const std::string app_id = editing_target_->app_id;
    const auto moved = MoveHomeFolderAppToRoot(
        draft_layout_, {HomeLayoutItemType::kFolder, editing_target_->folder_id}, app_id);
    if (moved.status != HomeLayoutEditStatus::kApplied || !moved.candidate.has_value()) {
        SetActionError(host, "Could not move app to Home.");
        return;
    }
    draft_layout_ = std::move(*moved.candidate);
    const HomeRootItemKey app{HomeLayoutItemType::kApp, app_id};
    editing_target_ = HomeLayoutEditTarget{
        .kind = HomeLayoutEditTargetKind::kRootItem,
        .root_item = app,
        .folder_id = {},
        .app_id = {},
    };
    editor_focus_item_ = app;
    editor_page_ = HomeArrangePage::kOverview;
    editor_error_status_.reset();
    editor_action_error_.clear();
    CreateUi(host);
}

void HomeArrangeController::DissolveDraftFolder(const Host& host) {
    if (!HasTarget() || editing_target_->kind != HomeLayoutEditTargetKind::kRootItem ||
        editing_target_->root_item.type != HomeLayoutItemType::kFolder ||
        editor_locked_ || !host.write_allowed) {
        return;
    }
    const auto folder_index = FindHomeRootItem(draft_layout_, editing_target_->root_item);
    if (!folder_index.has_value() || draft_layout_.items[*folder_index].apps.empty()) {
        SetActionError(host, "Folder is no longer available.");
        return;
    }
    const std::string first_app = draft_layout_.items[*folder_index].apps.front();
    const auto dissolved = DissolveHomeFolder(draft_layout_, editing_target_->root_item);
    if (dissolved.status != HomeLayoutEditStatus::kApplied || !dissolved.candidate.has_value()) {
        SetActionError(host, "Could not dissolve folder.");
        return;
    }
    draft_layout_ = std::move(*dissolved.candidate);
    const HomeRootItemKey app{HomeLayoutItemType::kApp, first_app};
    editing_target_ = HomeLayoutEditTarget{
        .kind = HomeLayoutEditTargetKind::kRootItem,
        .root_item = app,
        .folder_id = {},
        .app_id = {},
    };
    editor_focus_item_ = app;
    editor_page_ = HomeArrangePage::kOverview;
    editor_error_status_.reset();
    editor_action_error_.clear();
    CreateUi(host);
}

void HomeArrangeController::OpenFolderNameDialog(const Host& host, HomeFolderNameMode mode) {
    if (!HasTarget() || host.ui == nullptr || folder_name_dialog_ != nullptr) {
        return;
    }
    std::string initial_name = "Folder";
    if (mode == HomeFolderNameMode::kRename) {
        if (editing_target_->kind != HomeLayoutEditTargetKind::kRootItem ||
            editing_target_->root_item.type != HomeLayoutItemType::kFolder) {
            return;
        }
        const auto folder_index = FindHomeRootItem(draft_layout_, editing_target_->root_item);
        if (!folder_index.has_value()) {
            return;
        }
        initial_name = draft_layout_.items[*folder_index].name;
    } else if (mode != HomeFolderNameMode::kCreate ||
               editing_target_->kind != HomeLayoutEditTargetKind::kRootItem ||
               editing_target_->root_item.type != HomeLayoutItemType::kApp) {
        return;
    }

    folder_name_mode_ = mode;
    folder_name_dialog_ = lv_obj_create(host.ui->screen());
    lv_obj_remove_style_all(folder_name_dialog_);
    lv_obj_set_size(folder_name_dialog_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(folder_name_dialog_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(folder_name_dialog_, LV_OPA_70, 0);
    lv_obj_clear_flag(folder_name_dialog_, LV_OBJ_FLAG_SCROLLABLE);

    auto* box = lv_obj_create(folder_name_dialog_);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 304, 112);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_style_bg_color(box, rodakos_theme_bg_secondary(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, 6, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    auto* cancel = RodakosCreateHeaderIconButton(box, ICON_CLOSE);
    lv_obj_set_size(cancel, 40, 40);
    lv_obj_align(cancel, LV_ALIGN_TOP_LEFT, 2, 0);
    BindButton(host, cancel, HomeArrangeAction::kCancelFolderName);
    auto* title = lv_label_create(box);
    lv_label_set_text(title, mode == HomeFolderNameMode::kCreate ? "New Folder" : "Rename Folder");
    lv_obj_set_style_text_color(title, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(title, &phone_font_14, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);
    auto* apply = RodakosCreateHeaderIconButton(box, ICON_CHECK);
    lv_obj_set_size(apply, 40, 40);
    lv_obj_align(apply, LV_ALIGN_TOP_RIGHT, -2, 0);
    BindButton(host, apply, HomeArrangeAction::kApplyFolderName);

    folder_name_textarea_ = lv_textarea_create(box);
    lv_obj_set_size(folder_name_textarea_, 288, 40);
    lv_obj_align(folder_name_textarea_, LV_ALIGN_TOP_MID, 0, 42);
    lv_textarea_set_one_line(folder_name_textarea_, true);
    lv_textarea_set_max_length(folder_name_textarea_, kHomeFolderNameMaxBytes);
    lv_textarea_set_text(folder_name_textarea_, initial_name.c_str());
    lv_obj_set_style_bg_color(folder_name_textarea_, rodakos_theme_bg_tertiary(), 0);
    lv_obj_set_style_text_color(folder_name_textarea_, rodakos_theme_text_primary(), 0);
    lv_obj_set_style_text_font(folder_name_textarea_, &phone_font_14, 0);
    lv_obj_set_style_border_width(folder_name_textarea_, 0, 0);
    lv_obj_set_style_radius(folder_name_textarea_, 6, 0);

    folder_name_error_label_ = lv_label_create(box);
    lv_label_set_text(folder_name_error_label_, "");
    lv_obj_set_size(folder_name_error_label_, 288, 22);
    lv_obj_align(folder_name_error_label_, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_label_set_long_mode(folder_name_error_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(folder_name_error_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(folder_name_error_label_, rodakos_theme_error(), 0);
    lv_obj_set_style_text_font(folder_name_error_label_, &phone_font_12, 0);
    lv_obj_add_flag(folder_name_error_label_, LV_OBJ_FLAG_HIDDEN);

    lv_obj_move_foreground(folder_name_dialog_);
    soft_keyboard_.Show(folder_name_textarea_);
}

void HomeArrangeController::CloseFolderNameDialog() {
    soft_keyboard_.Hide();
    if (folder_name_dialog_ != nullptr && lv_obj_is_valid(folder_name_dialog_)) {
        lv_obj_delete(folder_name_dialog_);
    }
    folder_name_dialog_ = nullptr;
    folder_name_textarea_ = nullptr;
    folder_name_error_label_ = nullptr;
    folder_name_mode_ = HomeFolderNameMode::kNone;
}

std::string HomeArrangeController::CurrentFolderNameText() const {
    return folder_name_textarea_ != nullptr
               ? std::string(lv_textarea_get_text(folder_name_textarea_))
               : std::string();
}

void HomeArrangeController::ApplyFolderName(const Host& host, std::string name) {
    if (!HasTarget() || folder_name_mode_ == HomeFolderNameMode::kNone) {
        return;
    }
    if (!IsValidHomeFolderName(name)) {
        if (folder_name_error_label_ != nullptr) {
            lv_label_set_text(folder_name_error_label_, "Use at most 24 UTF-8 bytes.");
            lv_obj_remove_flag(folder_name_error_label_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    HomeLayoutEditResult edited;
    std::optional<HomeRootItemKey> next_focus;
    if (folder_name_mode_ == HomeFolderNameMode::kCreate) {
        const auto folder_id = GenerateUniqueHomeFolderId(
            draft_layout_, []() { return esp_random(); });
        if (!folder_id.has_value()) {
            if (folder_name_error_label_ != nullptr) {
                lv_label_set_text(folder_name_error_label_, "Could not allocate a folder ID.");
                lv_obj_remove_flag(folder_name_error_label_, LV_OBJ_FLAG_HIDDEN);
            }
            return;
        }
        edited = CreateHomeFolder(draft_layout_, *folder_id, std::move(name),
                                  {editing_target_->root_item});
        next_focus = HomeRootItemKey{HomeLayoutItemType::kFolder, *folder_id};
    } else {
        edited = RenameHomeFolder(draft_layout_, editing_target_->root_item, std::move(name));
        next_focus = editing_target_->root_item;
    }

    if (edited.status == HomeLayoutEditStatus::kNoChange) {
        CloseFolderNameDialog();
        editor_page_ = HomeArrangePage::kOverview;
        CreateUi(host);
        return;
    }
    if (edited.status != HomeLayoutEditStatus::kApplied ||
        !edited.candidate.has_value() || !next_focus.has_value()) {
        if (folder_name_error_label_ != nullptr) {
            lv_label_set_text(folder_name_error_label_, "Folder name was not applied.");
            lv_obj_remove_flag(folder_name_error_label_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    draft_layout_ = std::move(*edited.candidate);
    editing_target_ = HomeLayoutEditTarget{
        .kind = HomeLayoutEditTargetKind::kRootItem,
        .root_item = *next_focus,
        .folder_id = {},
        .app_id = {},
    };
    editor_focus_item_ = next_focus;
    editor_error_status_.reset();
    editor_action_error_.clear();
    editor_page_ = HomeArrangePage::kOverview;
    CloseFolderNameDialog();
    CreateUi(host);
}

void HomeArrangeController::SetActionError(const Host& host, std::string message) {
    editor_action_error_ = std::move(message);
    editor_error_status_.reset();
    if (editor_page_ != HomeArrangePage::kOverview) {
        editor_page_ = HomeArrangePage::kOverview;
        CreateUi(host);
    } else {
        UpdateUi(host);
    }
}

void HomeArrangeController::SaveDraft(const Host& host) {
    if (!HasTarget() || host.live_layout == nullptr || host.save_layout == nullptr ||
        host.apply_saved_layout == nullptr) {
        return;
    }
    if (draft_layout_ == *host.live_layout) {
        Close(host);
        return;
    }
    if (editor_locked_ || !host.write_allowed || !host.store_write_allowed) {
        ShowSaveFailure(host, HomeLayoutSaveStatus::kReadOnly);
        return;
    }

    bool store_write_allowed = host.store_write_allowed;
    HomeLayoutSaveResult saved =
        host.save_layout(host.context, draft_layout_, &store_write_allowed);
    if (saved.status != HomeLayoutSaveStatus::kSaved || !saved.layout.has_value()) {
        Host updated_host = host;
        updated_host.store_write_allowed = store_write_allowed;
        ShowSaveFailure(updated_host, saved.status);
        return;
    }

    const auto focused_item = editor_focus_item_;
    ClearSessionState();
    host.apply_saved_layout(host.context, std::move(*saved.layout), focused_item);
}

void HomeArrangeController::UpdateUi(const Host& host) {
    if (!HasTarget() || layout_editor_ == nullptr || editor_page_ != HomeArrangePage::kOverview) {
        return;
    }
    HomeLayoutEditorState state;
    if (editing_target_->kind == HomeLayoutEditTargetKind::kRootItem) {
        state = ResolveHomeRootEditorState(draft_layout_, editing_target_->root_item);
    } else {
        const HomeRootItemKey folder{HomeLayoutItemType::kFolder, editing_target_->folder_id};
        state = ResolveHomeFolderAppEditorState(draft_layout_, folder, editing_target_->app_id);
    }

    if (!state.position.has_value()) {
        SetButtonEnabled(editor_previous_button_, false);
        SetButtonEnabled(editor_next_button_, false);
        SetButtonEnabled(editor_done_button_, false);
        SetButtonEnabled(editor_primary_action_, false);
        SetButtonEnabled(editor_secondary_action_, false);
        return;
    }
    const std::string position_text =
        std::to_string(*state.position + 1) + " / " + std::to_string(state.position_count);
    if (editor_position_label_ != nullptr) {
        lv_label_set_text(editor_position_label_, position_text.c_str());
    }

    const bool editing_enabled =
        host.write_allowed && host.store_write_allowed && !editor_locked_ && !host.action_pending;
    SetButtonEnabled(editor_previous_button_, editing_enabled && state.can_previous);
    SetButtonEnabled(editor_next_button_, editing_enabled && state.can_next);
    SetButtonEnabled(editor_done_button_, editing_enabled);
    if (editing_target_->kind == HomeLayoutEditTargetKind::kFolderApp ||
        editing_target_->root_item.type == HomeLayoutItemType::kApp) {
        SetButtonEnabled(editor_primary_action_, editing_enabled && state.can_open_destination);
    } else {
        SetButtonEnabled(editor_primary_action_, editing_enabled);
    }
    SetButtonEnabled(editor_secondary_action_, editing_enabled);

    if (editor_error_label_ != nullptr) {
        const char* message = nullptr;
        if (!editor_action_error_.empty()) {
            message = editor_action_error_.c_str();
        } else if (editor_error_status_.has_value()) {
            message = LayoutSaveFailureText(*editor_error_status_);
        }
        if (message != nullptr) {
            lv_label_set_text(editor_error_label_, message);
            lv_obj_remove_flag(editor_error_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text(editor_error_label_, "");
            lv_obj_add_flag(editor_error_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void HomeArrangeController::ShowSaveFailure(const Host& host, HomeLayoutSaveStatus status) {
    editor_error_status_ = status;
    editor_action_error_.clear();
    const bool lock_session = HomeLayoutSaveLocksEditing(status);
    editor_locked_ = editor_locked_ || lock_session || !host.store_write_allowed;
    if (host.update_write_allowed != nullptr) {
        host.update_write_allowed(host.context, lock_session);
    }
    Host updated_host = host;
    updated_host.write_allowed = host.store_write_allowed && !lock_session;
    editor_page_ = HomeArrangePage::kOverview;
    if (layout_editor_ == nullptr || !lv_obj_is_valid(layout_editor_)) {
        CreateUi(updated_host);
    } else {
        UpdateUi(updated_host);
    }
}

void HomeArrangeController::ShowQueueFailure(const Host& host, bool is_cancel) {
    if (layout_editor_ == nullptr) {
        return;
    }
    editor_error_status_.reset();
    UpdateUi(host);
    if (editor_error_label_ != nullptr) {
        lv_label_set_text(editor_error_label_,
                          is_cancel ? "Could not close editor." : "Action unavailable.");
        lv_obj_remove_flag(editor_error_label_, LV_OBJ_FLAG_HIDDEN);
    }
}

}  // namespace rodakos
