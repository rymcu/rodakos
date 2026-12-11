#pragma once

#include "apps/home/home_arrange_controller.h"
#include "apps/home/home_collection_modal.h"
#include "apps/home/home_layout_model.h"
#include "apps/home/home_layout_store.h"
#include "phone_os/phone_app.h"

#include <lvgl.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

class PhoneAppContext;
class PhoneAppRegistry;
class PhoneUi;

class HomeApp final : public PhoneApp {
public:
    explicit HomeApp(std::shared_ptr<rodakos::HomePageSession> page_session = nullptr);

    bool OnCreate(PhoneAppContext& context) override;
    void OnResume() override {}
    void OnPause() override {}
    void OnDestroy() override;
    bool OnThemeChanged(PhoneAppContext& context) override;
    bool OnHomeRequested() override;
    bool WantsBottomAreaClear() const override;
    void UpdateClock();
    void UpdateInboxEntry();
    void OnHeaderTimerTick();

private:
    using LayoutEditTargetKind = rodakos::HomeLayoutEditTargetKind;
    using LayoutEditTarget = rodakos::HomeLayoutEditTarget;

    struct DeferredEditPayload;
    struct DeferredLaunchPayload;
    struct TilePayload;

    static void InboxButtonEvent(lv_event_t* event);

    enum class DeferredEditAction {
        kOpen,
        kCloseCollection,
        kCancel,
        kSave,
        kOpenDestination,
        kCloseEditorSubview,
        kOpenCreateName,
        kOpenRenameName,
        kCloseFolderName,
        kApplyFolderName,
        kMoveToFolder,
        kMoveOut,
        kOpenDissolveConfirm,
        kDissolve,
    };

    enum class TileAction {
        kLaunchApp,
        kOpenFolder,
        kOpenAllApps,
        kCloseCollection,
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

    static void AppButtonEvent(lv_event_t* event);
    static TilePayload* AllocateTilePayload();
    static void ReleaseTilePayload(TilePayload* payload);
    static void TileviewEvent(lv_event_t* event);
    static void RunDeferredEdit(void* data);
    static void RunDeferredLaunch(void* data);
    static void RunDeferredPageWindow(void* data);
    static TileAction ToTileAction(rodakos::HomeArrangeAction action);

    bool CreateUi(PhoneAppContext& context);
    bool LoadLayout(PhoneAppContext& context);
    void DestroyUi();
    void ResetUiPointers();
    void QueueLaunch(const std::string& app_id);
    void CancelPendingLaunch();
    void QueuePageWindowRefresh();
    void CancelPendingPageWindowRefresh();
    size_t ActivePageIndex() const;
    bool PopulateHomePage(size_t page_index);
    bool RefreshHomePageWindow(size_t active_page);
    void UpdateActivePageDirections(size_t active_page);
    void QueueEditAction(
        DeferredEditAction action,
        std::optional<LayoutEditTarget> target = std::nullopt,
        std::string value = {});
    void CancelPendingEditAction();
    void UpdatePageIndicator();
    void UpdateBatteryStatus();
    TilePayload* BindTileAction(
        lv_obj_t* object,
        TileAction action,
        std::string id = {},
        std::optional<LayoutEditTarget> editable_target = std::nullopt);
    void ActivateTile(TileAction action, const std::string& id);
    rodakos::HomeCollectionModal::Host MakeCollectionHost();
    rodakos::HomeArrangeController::Host MakeArrangeHost();
    void OpenFolder(const std::string& folder_id);
    void OpenAllApps();
    void CloseCollection();
    bool HasEditingTarget() const { return arrange_.HasTarget(); }
    void CreateLayoutEditorUi();
    bool RebuildUi();

    PhoneAppContext* context_ = nullptr;
    PhoneUi* ui_ = nullptr;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* body_ = nullptr;
    lv_obj_t* footer_ = nullptr;
    lv_obj_t* tileview_ = nullptr;
    rodakos::HomeCollectionModal collection_modal_;
    rodakos::HomeArrangeController arrange_;
    lv_obj_t* page_indicator_ = nullptr;
    lv_obj_t* clock_label_ = nullptr;
    lv_obj_t* status_cluster_ = nullptr;
    lv_obj_t* wifi_label_ = nullptr;
    lv_obj_t* battery_icon_ = nullptr;
    lv_obj_t* battery_label_ = nullptr;
    // Fixed message center entry between the clock and the status cluster. It stays on the
    // first screen even when the user's layout moves the Messages app to a later page.
    lv_obj_t* inbox_button_ = nullptr;
    lv_obj_t* inbox_dot_ = nullptr;
    uint32_t inbox_revision_shown_ = UINT32_MAX;
    lv_timer_t* header_timer_ = nullptr;
    bool header_timer_fast_ = false;
    uint8_t header_tick_phase_ = 0;
    DeferredEditPayload* pending_edit_ = nullptr;
    DeferredLaunchPayload* pending_launch_ = nullptr;
    bool edit_action_pending_ = false;
    bool launch_pending_ = false;
    bool page_window_refresh_pending_ = false;
    size_t pending_page_window_ = 0;
    int battery_refresh_ticks_ = 0;
    std::vector<lv_obj_t*> page_tiles_;
    std::vector<bool> page_populated_;
    rodakos::HomeLayoutStore layout_store_;
    rodakos::HomeLayout layout_;
    rodakos::HomeLayoutProjection projection_;
    std::shared_ptr<rodakos::HomePageSession> page_session_;
    bool layout_write_allowed_ = false;
};

void RegisterHomeApp(PhoneAppRegistry& registry);
