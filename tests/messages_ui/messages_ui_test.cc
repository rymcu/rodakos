#include "test_framework.h"

#include "apps/messages/messages_app.h"
#include "phone_os/inbox_service.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_os/phone_shell.h"
#include "phone_os/phone_system.h"
#include "phone_os/voice_turn_progress.h"
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "phone_ui/rodakos_theme.h"
#include "rodakos_adapters/backlight_adapter.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "settings.h"

#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

#include <src/others/test/lv_test.h>

namespace {

void Pump(uint32_t ms = 20) {
    lv_test_wait(ms);
    lv_obj_update_layout(lv_screen_active());
    lv_obj_update_layout(lv_layer_top());
}

void MaybeSaveScreenshot(const char* name) {
    const char* dir = std::getenv("RODAKOS_MESSAGES_UI_SCREENSHOT_DIR");
    if (dir == nullptr || dir[0] == '\0') {
        return;
    }
    Pump(100);
    lv_refr_now(lv_display_get_default());
    const auto* frame = lv_display_get_buf_active(lv_display_get_default());
    if (frame == nullptr || frame->data == nullptr) {
        return;
    }
    const std::string path = std::string(dir) + "/" + name + ".ppm";
    std::ofstream out(path, std::ios::binary);
    out << "P6\n320 240\n255\n";
    for (int y = 0; y < 240; ++y) {
        for (int x = 0; x < 320; ++x) {
            const auto* p = frame->data + y * frame->header.stride + x * 4;
            const char rgb[] = {
                static_cast<char>(p[2]),
                static_cast<char>(p[1]),
                static_cast<char>(p[0]),
            };
            out.write(rgb, 3);
        }
    }
}

bool AreasOverlap(const lv_area_t& a, const lv_area_t& b) {
    return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2;
}

bool AreaInside(const lv_area_t& inner, const lv_area_t& outer) {
    return inner.x1 >= outer.x1 && inner.x2 <= outer.x2 &&
           inner.y1 >= outer.y1 && inner.y2 <= outer.y2;
}

void CollectLabels(lv_obj_t* root, std::vector<lv_obj_t*>& out) {
    if (root == nullptr || lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_check_type(root, &lv_label_class)) {
        out.push_back(root);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(root); ++i) {
        CollectLabels(lv_obj_get_child(root, static_cast<int32_t>(i)), out);
    }
}

int CountTextContaining(lv_obj_t* root, const std::string& needle) {
    std::vector<lv_obj_t*> labels;
    CollectLabels(root, labels);
    int matches = 0;
    for (lv_obj_t* label : labels) {
        const std::string value = lv_label_get_text(label);
        if (value.find(needle) != std::string::npos) {
            ++matches;
        }
    }
    return matches;
}

bool HasExactText(lv_obj_t* root, const std::string& expected) {
    std::vector<lv_obj_t*> labels;
    CollectLabels(root, labels);
    for (lv_obj_t* label : labels) {
        if (expected == lv_label_get_text(label)) {
            return true;
        }
    }
    return false;
}

void Click(lv_obj_t* obj) {
    RODAK_CHECK(obj != nullptr);
    lv_obj_send_event(obj, LV_EVENT_CLICKED, nullptr);
    Pump();
}

struct MessagesFixture {
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    rodakos::InboxService inbox;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    MessagesApp app;

    MessagesFixture() {
        rodakos_theme_init(RODAKOS_THEME_DARK);
        lv_obj_clean(lv_screen_active());
        lv_obj_clean(lv_layer_top());
        services.SetInbox(&inbox);
        services.SetInboxSummary(&inbox);
    }

    ~MessagesFixture() {
        app.OnDestroy();
        lv_obj_clean(lv_screen_active());
        lv_obj_clean(lv_layer_top());
    }
};

class ScriptedVoiceProgress final : public rodakos::VoiceTurnProgressProvider {
public:
    rodakos::VoiceTurnProgressSnapshot GetTurnProgressSnapshot() override { return snapshot; }
    uint32_t GetVoiceDisplayRevision() override { return snapshot.revision; }

    rodakos::VoiceTurnProgressSnapshot snapshot;
};

struct ShellFixture {
    PhoneUi ui{320, 240};
    PhoneServices services;
    PhoneSystem system;
    ScriptedVoiceProgress progress;
    WiFiAdapter wifi;
    BacklightAdapter backlight;
    PhoneShell shell{system, ui, services};

    ShellFixture() {
        rodakos_theme_init(RODAKOS_THEME_DARK);
        lv_obj_clean(lv_screen_active());
        lv_obj_clean(lv_layer_top());
        ui.SetPrimaryInput(lv_test_indev_get_indev(LV_INDEV_TYPE_POINTER));
        services.SetVoiceTurnProgress(&progress);
        services.SetWiFi(&wifi);
        services.SetBacklight(&backlight);
        RODAK_CHECK(shell.Initialize());
    }

    ~ShellFixture() {
        if (shell.voice_timer_ != nullptr) {
            lv_timer_delete(shell.voice_timer_);
            shell.voice_timer_ = nullptr;
        }
        if (shell.clock_timer_ != nullptr) {
            lv_timer_delete(shell.clock_timer_);
            shell.clock_timer_ = nullptr;
        }
        if (lv_indev_t* indev = ui.primary_input(); indev != nullptr) {
            lv_indev_remove_event_cb_with_user_data(indev, PhoneShell::IndevEventCallback, &shell);
        }
        lv_async_call_cancel(PhoneShell::ApplyPendingModeAsync, &shell);
        lv_async_call_cancel(PhoneShell::OpenSettingsAsync, &shell);
        shell.DestroyVoiceOverlay();
        shell.DestroyOverlay();
        if (shell.remote_indicator_ != nullptr && lv_obj_is_valid(shell.remote_indicator_)) {
            lv_obj_delete(shell.remote_indicator_);
            shell.remote_indicator_ = nullptr;
        }
        lv_obj_clean(lv_layer_top());
        lv_obj_clean(lv_screen_active());
    }
};

}  // namespace

RODAK_TEST("messages list keeps every child disjoint for duplicate alerts and multi-day rows") {
    MessagesFixture f;
    f.inbox.model.SetBound(true);
    f.inbox.model.SetOnline(true);

    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    const int64_t today_s = now_s > 100000 ? (now_s - 60) : 1795000100;
    const int64_t older_s = today_s - 3 * 86400;

    rodakos::InboxSnapshot snap;
    snap.inbox_revision = 5;
    snap.unread_count = 2;

    // Exact reproduction of the hardware photo: a long notice whose body repeats its title.
    rodakos::InboxItem alert;
    alert.notice_id = "n-alert";
    alert.kind = rodakos::InboxKind::kNotice;
    alert.title = "主人，RodakOS RYMCU ESP32-S3-DevKitC-1 离线十分钟了，看看是不是没电或网络断了。";
    alert.body = alert.title;
    alert.created_at = today_s;
    alert.unread = true;
    alert.revision = 1;
    snap.items.push_back(alert);

    // Older-day todo with a long title, multi-line body, and MM-DD HH:MM timestamp.
    rodakos::InboxItem todo;
    todo.notice_id = "n-todo";
    todo.kind = rodakos::InboxKind::kTodo;
    todo.title = "检查书房网关与 ESP32-S3-DevKitC-1 供电稳定性及固件版本";
    todo.body = "第一阶段检查交换机网口指示灯\n第二阶段核对路由器 DHCP 租约与 MQTT 重连日志";
    todo.created_at = older_s;
    todo.unread = true;
    todo.revision = 2;
    todo.task_id = "t-1";
    todo.occurrence_id = "o-1";
    todo.todo_state = rodakos::InboxTodoState::kOpen;
    todo.op_state = rodakos::InboxOpState::kSubmitting;
    snap.items.push_back(todo);

    // Notice whose body starts with the title prefix followed by a colon and extra detail.
    rodakos::InboxItem prefixed;
    prefixed.notice_id = "n-prefixed";
    prefixed.kind = rodakos::InboxKind::kNotice;
    prefixed.title = "固件校验完成";
    prefixed.body = "固件校验完成：SHA-256 签名一致，下次重启自动生效。";
    prefixed.created_at = older_s;
    prefixed.unread = false;
    prefixed.revision = 1;
    snap.items.push_back(prefixed);

    f.inbox.model.ApplySnapshot(snap, older_s);
    RODAK_CHECK(f.app.OnCreate(f.context));
    Pump();
    MaybeSaveScreenshot("messages_list_overview");

    RODAK_CHECK(f.app.content_ != nullptr);
    RODAK_CHECK_EQ(lv_obj_get_child_count(f.app.content_), 2u);

    // Filter bar: the three filter pills and the sync status label must never overlap.
    lv_obj_t* filter_bar = lv_obj_get_child(f.app.content_, 0);
    lv_area_t bar_area;
    lv_obj_get_coords(filter_bar, &bar_area);
    const uint32_t bar_children = lv_obj_get_child_count(filter_bar);
    RODAK_CHECK_EQ(bar_children, 4u);
    for (uint32_t i = 0; i < bar_children; ++i) {
        lv_area_t ci;
        lv_obj_get_coords(lv_obj_get_child(filter_bar, static_cast<int32_t>(i)), &ci);
        RODAK_CHECK(AreaInside(ci, bar_area));
        for (uint32_t j = i + 1; j < bar_children; ++j) {
            lv_area_t cj;
            lv_obj_get_coords(lv_obj_get_child(filter_bar, static_cast<int32_t>(j)), &cj);
            RODAK_CHECK_FALSE(AreasOverlap(ci, cj));
        }
    }

    // List rows: every child inside each card must stay inside the card and never overlap a sibling.
    lv_obj_t* list = lv_obj_get_child(f.app.content_, 1);
    RODAK_CHECK_EQ(lv_obj_get_child_count(list), 3u);
    for (uint32_t r = 0; r < 3; ++r) {
        lv_obj_t* row = lv_obj_get_child(list, static_cast<int32_t>(r));
        lv_area_t row_area;
        lv_obj_get_coords(row, &row_area);
        const uint32_t n = lv_obj_get_child_count(row);
        RODAK_CHECK(n >= 3u);
        for (uint32_t i = 0; i < n; ++i) {
            lv_area_t ci;
            lv_obj_get_coords(lv_obj_get_child(row, static_cast<int32_t>(i)), &ci);
            RODAK_CHECK(AreaInside(ci, row_area));
            for (uint32_t j = i + 1; j < n; ++j) {
                lv_area_t cj;
                lv_obj_get_coords(lv_obj_get_child(row, static_cast<int32_t>(j)), &cj);
                RODAK_CHECK_FALSE(AreasOverlap(ci, cj));
            }
        }
    }

    // Row 0 (alert with title == body) must have only 1 text label for the message (plus time & chip),
    // never duplicating the body text as a second colliding preview label.
    lv_obj_t* alert_row = lv_obj_get_child(list, 0);
    RODAK_CHECK_EQ(CountTextContaining(alert_row, "主人"), 1);

    // Row 2 (prefixed body) strips the repeated "固件校验完成：" prefix from its preview line.
    lv_obj_t* prefixed_row = lv_obj_get_child(list, 2);
    RODAK_CHECK_EQ(CountTextContaining(prefixed_row, "固件校验完成"), 1);
    RODAK_CHECK_EQ(CountTextContaining(prefixed_row, "SHA-256"), 1);
}

RODAK_TEST("messages detail deduplicates identical body text and syncs header action icon") {
    MessagesFixture f;
    f.inbox.model.SetBound(true);
    f.inbox.model.SetOnline(true);

    rodakos::InboxSnapshot snap;
    snap.inbox_revision = 1;
    snap.unread_count = 1;
    rodakos::InboxItem alert;
    alert.notice_id = "n-dup";
    alert.kind = rodakos::InboxKind::kNotice;
    alert.title = "主人，RodakOS RYMCU ESP32-S3-DevKitC-1 离线十分钟了，看看是不是没电或网络断了。";
    alert.body = alert.title;
    alert.created_at = 1795000000;
    alert.unread = true;
    alert.revision = 1;
    snap.items.push_back(alert);
    f.inbox.model.ApplySnapshot(snap, 1795000100);

    RODAK_CHECK(f.app.OnCreate(f.context));
    Pump();
    RODAK_CHECK(f.app.action_button_ != nullptr);
    lv_obj_t* action_icon = lv_obj_get_child(f.app.action_button_, 0);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(action_icon)), std::string(ICON_REFRESH));

    const uint32_t sync_before = f.inbox.sync_requests;
    Click(f.app.action_button_);
    RODAK_CHECK_EQ(f.inbox.sync_requests, sync_before + 1);
    RODAK_CHECK_EQ(f.navigation.home_count, 0);

    // Open the notice detail: body == title must appear once, and header action switches to Home.
    lv_obj_t* list = lv_obj_get_child(f.app.content_, 1);
    Click(lv_obj_get_child(list, 0));
    MaybeSaveScreenshot("messages_detail_dedup");

    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.title_label_)), std::string("通知详情"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(action_icon)), std::string(ICON_HOME));
    RODAK_CHECK_EQ(CountTextContaining(f.app.content_, "离线十分钟了"), 1);

    Click(f.app.action_button_);
    Pump();
    RODAK_CHECK_EQ(f.navigation.home_count, 1);

    // Filter switching to Todo when only a Notice exists shows the dedicated Todo empty state.
    RODAK_CHECK(f.app.OnBackRequested());
    Pump();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(action_icon)), std::string(ICON_REFRESH));
    lv_obj_t* filter_bar = lv_obj_get_child(f.app.content_, 0);
    Click(lv_obj_get_child(filter_bar, 1));
    RODAK_CHECK(HasExactText(f.app.content_, "暂无待办事项"));
}

RODAK_TEST("phone shell voice caption bar renders 3 to 5 lines completely without vertical clipping") {
    ShellFixture f;

    // Put a background label on screen so screenshots also show contrast over underlying app text.
    lv_obj_t* bg = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(bg);
    lv_obj_set_size(bg, 320, 240);
    lv_obj_set_style_bg_color(bg, rodakos_theme_bg_primary(), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
    lv_obj_t* bg_text = lv_label_create(bg);
    lv_label_set_text(bg_text, "底部背景应用文字示例 · 检查多行毛玻璃字幕对比度");
    lv_obj_set_style_text_font(bg_text, &phone_font_14, 0);
    lv_obj_set_style_text_color(bg_text, rodakos_theme_text_secondary(), 0);
    lv_obj_align(bg_text, LV_ALIGN_BOTTOM_MID, 0, -24);

    const lv_area_t screen_bounds = {0, 0, 319, 239};
    const char* cases[] = {
        "好的，马上为您开启客厅灯。",
        "明天北京多云转晴，气温 6 到 18 摄氏度，适宜户外活动。",
        "主人，RodakOS RYMCU ESP32-S3-DevKitC-1 离线十分钟了，看看是不是没电或网络断了。",
        "今天下午多云转晴，最高气温十八摄氏度，夜间有三级偏北风，早晚温差较大，出门记得添件厚外套注意保暖。",
    };

    uint32_t rev = 1;
    for (size_t idx = 0; idx < 4; ++idx) {
        f.progress.snapshot.caption = cases[idx];
        f.progress.snapshot.revision = ++rev;
        f.shell.UpdateVoiceOverlay();
        Pump();

        RODAK_CHECK(f.shell.voice_overlay_ != nullptr);
        RODAK_CHECK(f.shell.voice_label_ != nullptr);

        lv_area_t overlay_area;
        lv_area_t label_area;
        lv_obj_get_coords(f.shell.voice_overlay_, &overlay_area);
        lv_obj_get_coords(f.shell.voice_label_, &label_area);
        RODAK_CHECK(AreaInside(overlay_area, screen_bounds));
        RODAK_CHECK(AreaInside(label_area, overlay_area));

        lv_point_t required = {0, 0};
        const int32_t line_space = lv_obj_get_style_text_line_space(f.shell.voice_label_, 0);
        lv_text_get_size(&required, cases[idx], &phone_font_14, 0, line_space,
                         lv_area_get_width(&label_area), LV_TEXT_FLAG_NONE);
        // Every 1..4 line caption must fit its full wrapped text height with zero vertical clipping.
        RODAK_CHECK(lv_area_get_height(&label_area) >= required.y);
        RODAK_CHECK_EQ(std::string(lv_label_get_text(f.shell.voice_label_)),
                       std::string(cases[idx]));

        if (idx == 2) {
            MaybeSaveScreenshot("voice_caption_three_lines");
        } else if (idx == 3) {
            MaybeSaveScreenshot("voice_caption_four_lines");
        }
    }

    // Extraordinary non-contract >5-line text caps at an exact full-line boundary with ellipsis
    // instead of slicing a 6th line horizontally in half.
    std::string oversized;
    for (int i = 0; i < 8; ++i) {
        oversized += "这是一段超长测试字幕用于验证五整行安全省略回退机制，";
    }
    f.progress.snapshot.caption = oversized;
    f.progress.snapshot.revision = ++rev;
    f.shell.UpdateVoiceOverlay();
    Pump();

    lv_area_t capped_area;
    lv_obj_get_coords(f.shell.voice_label_, &capped_area);
    const int32_t line_h = lv_font_get_line_height(&phone_font_14);
    const int32_t line_sp = lv_obj_get_style_text_line_space(f.shell.voice_label_, 0);
    const int32_t five_lines_h = 5 * line_h + 4 * line_sp;
    RODAK_CHECK_EQ(lv_area_get_height(&capped_area), five_lines_h);
    RODAK_CHECK_EQ(lv_label_get_long_mode(f.shell.voice_label_), LV_LABEL_LONG_DOT);
}
