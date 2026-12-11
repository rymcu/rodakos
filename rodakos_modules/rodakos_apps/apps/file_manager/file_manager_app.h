#pragma once

#include "phone_os/phone_app.h"
#include "phone_ui/image_library.h"
#include "rodakos_adapters/file_service.h"

#include <lvgl.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class PhoneAppContext;
class PhoneAppRegistry;
class PhoneUi;

class FileManagerApp final : public PhoneApp {
public:
    bool OnCreate(PhoneAppContext& context) override;
    void OnResume() override {}
    void OnPause() override {}
    void OnDestroy() override;
    bool OnBackRequested() override;

    void OpenEntry(size_t index);
    // LVGL thread: the free-space sample for |generation| from the shared card probe worker.
    void OnCapacityProbed(uint32_t generation, bool known, const rodakos::FileService::Capacity& capacity);

private:
    enum class ViewMode {
        kList,
        kPreview,
        kInfo,
    };

    enum class DirectoryStatus {
        kReady,
        kServiceUnavailable,
        kStorageUnavailable,
        kMissing,
        kReadFailed,
        kCardBusy,
    };

    // Card work deferred until no SD probe worker can hold the FileService lock.
    enum class CardWork {
        kNone,
        kDirectory,
        kPreview,
    };

    void CreateUi();
    void RebuildList();
    void UpdateHeader();
    void UpdateStrip();
    bool LoadDirectory(const std::string& path);
    void ShowListView();
    void ShowImagePreview(const rodakos::FileEntry& entry);
    void ShowPreviewError(const char* message);
    void TogglePreviewChrome();
    void ShowFileInfo(const rodakos::FileEntry& entry);
    void AskDelete();
    void CloseDeleteDialog();
    void ConfirmDelete();
    void NavigateBack();
    void NavigateHome();
    void RefreshDirectory();
    void ReleaseCurrentImage();
    void RequestCapacity();
    void WaitForCard(CardWork work);
    void ResumeCardWork();
    const char* DirectoryTitle() const;
    const char* DirectoryHint() const;

    std::string ParentPath() const;

    PhoneAppContext* context_ = nullptr;
    PhoneUi* ui_ = nullptr;
    rodakos::FileService* file_service_ = nullptr;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* header_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* refresh_button_ = nullptr;
    lv_obj_t* strip_ = nullptr;
    lv_obj_t* strip_left_label_ = nullptr;
    lv_obj_t* strip_right_label_ = nullptr;
    lv_obj_t* list_container_ = nullptr;
    lv_obj_t* status_box_ = nullptr;
    lv_obj_t* preview_body_ = nullptr;
    lv_obj_t* preview_image_ = nullptr;
    lv_obj_t* preview_top_ = nullptr;
    lv_obj_t* preview_bottom_ = nullptr;
    lv_obj_t* preview_title_label_ = nullptr;
    lv_obj_t* preview_size_label_ = nullptr;
    lv_obj_t* preview_notice_ = nullptr;
    lv_obj_t* preview_error_label_ = nullptr;
    lv_obj_t* preview_retry_button_ = nullptr;
    lv_obj_t* info_body_ = nullptr;
    lv_obj_t* info_icon_label_ = nullptr;
    lv_obj_t* info_title_label_ = nullptr;
    lv_obj_t* info_path_label_ = nullptr;
    lv_obj_t* info_type_label_ = nullptr;
    lv_obj_t* info_size_label_ = nullptr;
    lv_obj_t* info_time_label_ = nullptr;
    lv_obj_t* info_delete_button_ = nullptr;
    lv_obj_t* delete_layer_ = nullptr;

    std::shared_ptr<rodakos::LvglImage> current_image_;
    // Free space comes from a worker (f_getfree can take seconds on a slow card); the strip shows
    // the last sample delivered to this instance.
    bool capacity_known_ = false;
    rodakos::FileService::Capacity capacity_{};
    // The request this instance still waits for; 0 when none.
    uint32_t capacity_probe_generation_ = 0;
    // Polls until the card is free, then runs |pending_card_work_| for this page.
    lv_timer_t* card_wait_timer_ = nullptr;
    CardWork pending_card_work_ = CardWork::kNone;
    std::vector<rodakos::FileEntry> entries_;
    rodakos::FileEntry preview_entry_{};
    rodakos::FileEntry info_entry_{};
    std::string current_path_ = "/";
    ViewMode view_mode_ = ViewMode::kList;
    // The info page was opened from a full-screen preview; back returns there.
    bool info_from_preview_ = false;
    bool preview_chrome_visible_ = true;
    DirectoryStatus directory_status_ = DirectoryStatus::kServiceUnavailable;
};

void RegisterFileManagerApp(PhoneAppRegistry& registry);
