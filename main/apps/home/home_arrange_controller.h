#pragma once

#include "apps/home/home_layout_model.h"
#include "apps/home/home_layout_store.h"
#include "phone_ui/soft_keyboard.h"

#include <lvgl.h>

#include <optional>
#include <string>

class PhoneAppRegistry;
class PhoneUi;

namespace rodakos {

class HomeCollectionModal;

enum class HomeLayoutEditTargetKind {
    kRootItem,
    kFolderApp,
};

struct HomeLayoutEditTarget {
    HomeLayoutEditTargetKind kind = HomeLayoutEditTargetKind::kRootItem;
    HomeRootItemKey root_item;
    std::string folder_id;
    std::string app_id;
};

enum class HomeArrangePage {
    kOverview,
    kDestination,
    kDissolveConfirm,
};

enum class HomeFolderNameMode {
    kNone,
    kCreate,
    kRename,
};

enum class HomeArrangeAction {
    kMovePrevious,
    kMoveNext,
    kOpenDestination,
    kSelectDestination,
    kCreateFolder,
    kRenameFolder,
    kMoveOut,
    kOpenDissolveConfirm,
    kConfirmDissolve,
    kCloseEditorSubview,
    kApplyFolderName,
    kCancelFolderName,
    kCancelEditing,
    kSaveEditing,
};

class HomeArrangeController {
public:
    struct Host {
        void* context = nullptr;
        lv_obj_t* body = nullptr;
        lv_obj_t* tileview = nullptr;
        lv_obj_t* page_indicator = nullptr;
        PhoneUi* ui = nullptr;
        const PhoneAppRegistry* registry = nullptr;
        HomeCollectionModal* collection_modal = nullptr;
        const HomeLayout* live_layout = nullptr;
        const HomeLayoutProjection* live_projection = nullptr;
        bool write_allowed = false;
        bool store_write_allowed = false;
        bool action_pending = false;
        void (*bind_action)(void* context,
                            lv_obj_t* object,
                            HomeArrangeAction action,
                            std::string id) = nullptr;
        HomeLayoutSaveResult (*save_layout)(void* context,
                                            const HomeLayout& draft,
                                            bool* store_write_allowed_out) = nullptr;
        void (*apply_saved_layout)(void* context,
                                   HomeLayout saved_layout,
                                   const std::optional<HomeRootItemKey>& focus_item) = nullptr;
        void (*update_write_allowed)(void* context, bool lock_session) = nullptr;
    };

    void Open(const Host& host, const HomeLayoutEditTarget& target);
    void RestoreIfOpen(const Host& host);
    void CreateUi(const Host& host);
    void OpenPage(const Host& host, HomeArrangePage page);
    void Close(const Host& host);
    void ResetUiPointers();
    void ResetAll();

    void MoveDraft(const Host& host, HomeMoveDirection direction);
    void MoveDraftToFolder(const Host& host, const std::string& folder_id);
    void MoveDraftOut(const Host& host);
    void DissolveDraftFolder(const Host& host);
    void OpenFolderNameDialog(const Host& host, HomeFolderNameMode mode);
    void CloseFolderNameDialog();
    void ApplyFolderName(const Host& host, std::string name);
    void SaveDraft(const Host& host);
    void UpdateUi(const Host& host);
    void ShowQueueFailure(const Host& host, bool is_cancel);

    bool HasTarget() const { return editing_target_.has_value(); }
    bool HasEditorUi() const { return layout_editor_ != nullptr; }
    bool HasFolderNameUi() const {
        return folder_name_dialog_ != nullptr || soft_keyboard_.IsVisible();
    }
    bool WantsBottomAreaClear() const {
        return HasTarget() || layout_editor_ != nullptr || soft_keyboard_.IsVisible();
    }
    std::string CurrentFolderNameText() const;

    lv_obj_t* editor() const { return layout_editor_; }
    lv_obj_t* next_button() const { return editor_next_button_; }
    lv_obj_t* done_button() const { return editor_done_button_; }
    const HomeLayout& draft_layout() const { return draft_layout_; }
    HomeLayout& mutable_draft_layout() { return draft_layout_; }

private:
    void CreateOverviewUi(const Host& host);
    void CreateDestinationUi(const Host& host);
    void CreateDissolveUi(const Host& host);
    void SetActionError(const Host& host, std::string message);
    void ShowSaveFailure(const Host& host, HomeLayoutSaveStatus status);
    void ClearSessionState();

    lv_obj_t* layout_editor_ = nullptr;
    lv_obj_t* editor_position_label_ = nullptr;
    lv_obj_t* editor_error_label_ = nullptr;
    lv_obj_t* editor_previous_button_ = nullptr;
    lv_obj_t* editor_next_button_ = nullptr;
    lv_obj_t* editor_done_button_ = nullptr;
    lv_obj_t* editor_primary_action_ = nullptr;
    lv_obj_t* editor_secondary_action_ = nullptr;
    lv_obj_t* folder_name_dialog_ = nullptr;
    lv_obj_t* folder_name_textarea_ = nullptr;
    lv_obj_t* folder_name_error_label_ = nullptr;
    bool editor_locked_ = false;
    std::optional<HomeLayoutEditTarget> editing_target_;
    std::optional<HomeRootItemKey> editor_focus_item_;
    std::optional<HomeLayoutSaveStatus> editor_error_status_;
    std::string editor_action_error_;
    HomeArrangePage editor_page_ = HomeArrangePage::kOverview;
    HomeFolderNameMode folder_name_mode_ = HomeFolderNameMode::kNone;
    HomeLayout draft_layout_;
    SoftKeyboard soft_keyboard_;
};

}  // namespace rodakos
