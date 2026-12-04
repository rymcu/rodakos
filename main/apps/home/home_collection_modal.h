#pragma once

#include "apps/home/home_layout_model.h"

#include <lvgl.h>

#include <string>
#include <vector>

class PhoneAppRegistry;

namespace rodakos {

class HomeCollectionModal {
public:
    enum class Kind {
        kNone,
        kFolder,
        kAllApps,
    };

    struct State {
        Kind kind = Kind::kNone;
        std::string folder_id;
    };

    struct Host {
        void* context = nullptr;
        lv_obj_t* body = nullptr;
        lv_obj_t* tileview = nullptr;
        lv_obj_t* page_indicator = nullptr;
        const PhoneAppRegistry* registry = nullptr;
        void (*bind_close)(void* context, lv_obj_t* button) = nullptr;
        void (*bind_app_row)(void* context,
                             lv_obj_t* row,
                             const std::string& app_id,
                             const std::string* folder_id_for_edit) = nullptr;
        void (*bind_folder_row)(void* context,
                                lv_obj_t* row,
                                const std::string& folder_id) = nullptr;
    };

    void OpenFolder(const Host& host, const HomeLayout& layout, const std::string& folder_id);
    void OpenAllApps(const Host& host, const HomeLayoutProjection& projection);
    void RestoreIfOpen(const Host& host,
                       const HomeLayout& layout,
                       const HomeLayoutProjection& projection);
    void Close(lv_obj_t* tileview, lv_obj_t* page_indicator);

    void Hide();
    bool ShowIfValid();
    void ClearState() { state_ = {}; }
    void ResetViewPointer() { view_ = nullptr; }

    bool is_open() const { return state_.kind != Kind::kNone; }
    const State& state() const { return state_; }
    lv_obj_t* view() const { return view_; }

private:
    void Open(const Host& host,
              const std::string& title,
              const std::vector<HomeLayoutItem>& items,
              State state);
    void AddRow(const Host& host, lv_obj_t* parent, const HomeLayoutItem& item);

    lv_obj_t* view_ = nullptr;
    State state_;
};

}  // namespace rodakos
