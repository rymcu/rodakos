#include "apps/settings/settings_app.h"
#include "phone_os/cloud_binding_coordinator.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_ui/phone_ui.h"
#include "rodakos_adapters/file_service.h"
#include "fake_cloud.h"
#include "settings.h"
#include "test_framework.h"
#include <freertos/task.h>
#include <esp_lvgl_port.h>
#include <src/others/test/lv_test.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>

namespace cloud_ui_test {
// Fails the Nth next nothrow allocation (0 = the very next one); -1 disables injection.
inline std::atomic<int> fail_nothrow_new_after{-1};
}

// Allocation stays with the sanitizer's operator new, so delete still matches.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    int remaining = cloud_ui_test::fail_nothrow_new_after.load();
    while (remaining >= 0) {
        if (cloud_ui_test::fail_nothrow_new_after.compare_exchange_weak(remaining, remaining - 1)) {
            if (remaining == 0) return nullptr;
            break;
        }
    }
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}

namespace {
void Pump() { lv_test_wait(50); lv_obj_update_layout(lv_screen_active()); }
std::string Text(lv_obj_t* label) { return label != nullptr ? lv_label_get_text(label) : "<null>"; }

// A card whose mount can be held open, to run cancellation and re-entry while it is in flight.
class ProbeFiles final : public rodakos::FileService {
public:
    bool Init() override {
        std::unique_lock<std::mutex> lock(mutex_);
        ++entered_;
        ++active_;
        max_active_ = std::max(max_active_, active_);
        changed_.notify_all();
        changed_.wait(lock, [&] { return !blocking_ || permits_ > 0; });
        if (blocking_) --permits_;
        --active_;
        return ready_;
    }
    void Block() { std::lock_guard<std::mutex> lock(mutex_); blocking_ = true; }
    void Unblock() { std::lock_guard<std::mutex> lock(mutex_); blocking_ = false; changed_.notify_all(); }
    void Release(unsigned count) {
        std::lock_guard<std::mutex> lock(mutex_);
        permits_ += count;
        changed_.notify_all();
    }
    // Bounded, so a probe that never comes fails its check instead of hanging the suite.
    bool WaitEntered(unsigned count) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(5), [&] { return entered_ >= count; });
    }
    void SetReady(bool ready) { std::lock_guard<std::mutex> lock(mutex_); ready_ = ready; }
    unsigned entered() { std::lock_guard<std::mutex> lock(mutex_); return entered_; }
    unsigned max_active() { std::lock_guard<std::mutex> lock(mutex_); return max_active_; }

    void Deinit() override {}
    bool IsMounted() const override { return false; }
    const char* GetMountPoint() const override { return "/sdcard"; }
    FileSystemType GetFileSystemType() const override { return FileSystemType::FATFS; }
    MediumType GetMediumType() const override { return MediumType::SDCard; }
    bool GetCapacity(Capacity&) override { return false; }
    bool ListDirectory(const std::string&, std::vector<rodakos::FileEntry>&) override { return false; }
    bool ReadFile(const std::string&, std::vector<uint8_t>&) override { return false; }
    bool WriteFile(const std::string&, const std::vector<uint8_t>&, bool) override { return false; }
    bool DeleteFile(const std::string&) override { return false; }
    bool DeleteDirectory(const std::string&) override { return false; }
    bool CreateDirectory(const std::string&) override { return false; }
    bool Rename(const std::string&, const std::string&) override { return false; }
    bool Exists(const std::string&) override { return false; }
    size_t GetFileSize(const std::string&) override { return 0; }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool blocking_ = false;
    bool ready_ = true;
    unsigned permits_ = 0;
    unsigned entered_ = 0;
    unsigned active_ = 0;
    unsigned max_active_ = 0;
};

struct Fixture {
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    rodakos::DeviceCloudConfigService cloud;
    rodakos::CloudBindingCoordinator coordinator;
    WiFiAdapter wifi;
    ProbeFiles files;
    SettingsApp app;
    bool destroyed = false;
    unsigned inbox_bound_resets = 0;
    unsigned bound_notifications = 0;
    std::vector<std::string> unbind_steps;
    Fixture() {
        cloud_ui_test::Reset();
        RODAK_CHECK_EQ(cloud_ui_test::PendingTasks(), 0U);
        cloud_ui_test::ResetTaskCounts();
        cloud_ui_test::tasks_returned = 0;
        cloud_ui_test::task_create_ok = true;
        cloud_ui_test::ui_lock_available = true;
        cloud_ui_test::fail_nothrow_new_after = -1;
        cloud_ui_test::config.aiot_registered = true;
        cloud_ui_test::config.aiot_activated = true;
        cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kCredentialsExpired;
        coordinator.SetHooks({
            .on_inbox_unbound = [&] { unbind_steps.push_back("inbox"); },
            .on_inbox_bound = [&] { ++inbox_bound_resets; },
            .on_appearance_forget = [&] { unbind_steps.push_back("appearance"); },
            .on_stop_camera_stream = [&] { unbind_steps.push_back("camera"); },
            .on_stop_display_stream = [&] { unbind_steps.push_back("display"); },
            .on_stop_voice = [&] { unbind_steps.push_back("voice"); },
            .on_stop_mqtt = [&] { unbind_steps.push_back("mqtt"); },
            .on_mqtt_reconnect = [&] { ++bound_notifications; },
        });
        services.SetDeviceCloud(&cloud);
        services.SetCloudBindingCoordinator(&coordinator);
        services.SetWiFi(&wifi);
        services.SetFileService(&files);
        ui.SetThemeName("dark");
        RODAK_CHECK(app.OnCreate(context)); Pump();
        // The real main page reads the 连接服务 row summary on its own worker; settle it first so
        // each case below starts with only the worker it creates itself.
        cloud_ui_test::RunTask("settings_sum"); Pump();
        app.ShowPage(SettingsPage::kDeviceCloud); Pump();
    }
    ~Fixture() {
        if (!destroyed) app.OnDestroy();
        files.Unblock();
        cloud_ui_test::RunTask();
        // PhoneUi lives for the whole device boot; drain its toast before this
        // stack fixture ends, while its normal application callback is still valid.
        lv_test_wait(1850); Pump(); lv_obj_clean(lv_screen_active());
    }
};
// While a probe worker runs on another thread, this thread is the LVGL thread and must hold
// the UI lock for any LVGL work, exactly as the device's LVGL task does.
void LockedPump(PhoneUi& ui) { PhoneUiLock lock(ui); Pump(); }
// Joins the worker even when a check throws, after freeing a mount that may still be held, so a
// regression reports its failing check rather than terminating on a joinable std::thread.
struct ProbeWorker {
    ProbeFiles& files;
    std::thread thread;
    ~ProbeWorker() { Join(); }
    void Join() {
        files.Unblock();
        if (thread.joinable()) thread.join();
    }
};
// Bounded, so an interleaving that never arrives fails its check instead of hanging the suite.
template <typename Predicate>
bool WaitFor(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
// lv_async_call queues one timer, so the count shows a callback queued and later run.
size_t TimerCount() {
    size_t count = 0;
    for (lv_timer_t* timer = lv_timer_get_next(nullptr); timer != nullptr; timer = lv_timer_get_next(timer)) {
        ++count;
    }
    return count;
}
// True when deleting |task| hits the fake's premature-delete guard. The guard aborts, so the
// delete runs in a forked child; the caller must have joined every worker thread.
bool DeleteAborts(TaskHandle_t task) {
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid == 0) {
        vTaskDelete(task);
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
// True when another thread can take the USB probe slot's lock, so nobody holds it. A guard whose
// last reference drops inside the slot lock sees it held. Callers keep other threads off the slot.
bool UsbProbeLockFree() {
    const SemaphoreHandle_t mutex = cloud_ui_test::caps_mutex.load();
    if (mutex == nullptr) return false;
    bool unlocked = false;
    std::thread([&] {
        if (mutex->mutex.try_lock()) {
            unlocked = true;
            mutex->mutex.unlock();
        }
    }).join();
    return unlocked;
}
struct GuardReleases {
    std::atomic<unsigned> released{0};
    std::atomic<unsigned> under_slot_lock{0};
};
std::shared_ptr<SettingsCloudRefreshGuard> TrackedGuard(SettingsApp& app, GuardReleases& releases) {
    std::shared_ptr<SettingsCloudRefreshGuard> guard(
        new SettingsCloudRefreshGuard, [&releases](SettingsCloudRefreshGuard* released) {
            if (!UsbProbeLockFree()) releases.under_slot_lock.fetch_add(1);
            releases.released.fetch_add(1);
            delete released;
        });
    guard->app.store(&app);
    return guard;
}
constexpr const char* kSdChecking = "正在检查 SD 卡…";
constexpr const char* kSdReady = "SD 卡：已插入";
constexpr const char* kSdMissing = "未检测到 SD 卡，无法进入";
}

RODAK_TEST("A bound device with expired credentials has a clickable retry separate from unbind") {
    Fixture f;
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "设备凭据需要更新");
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.cloud_pairing_button_, LV_OBJ_FLAG_HIDDEN));
    // 重试 is the primary action; 解除连接 is reached through 详情, never next to 重试.
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.cloud_secondary_button_, LV_OBJ_FLAG_HIDDEN));
    lv_area_t retry;
    lv_obj_scroll_to_view(f.app.cloud_pairing_button_, LV_ANIM_OFF); Pump();
    lv_obj_get_coords(f.app.cloud_pairing_button_, &retry);
    RODAK_CHECK(retry.y1 >= 40); RODAK_CHECK(retry.y2 < 240);
    lv_test_mouse_click_at((retry.x1 + retry.x2) / 2, (retry.y1 + retry.y2) / 2);
    RODAK_CHECK(f.app.cloud_refresh_guard_->refresh_in_progress.load());
    cloud_ui_test::config.has_aiot_config = true;
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kVoiceUnavailable;
    cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::refreshes, 1U);
    RODAK_CHECK_EQ(cloud_ui_test::unbinds, 0U);
    RODAK_CHECK_EQ(f.bound_notifications, 1U);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "语音服务不可用");
}

RODAK_TEST("A rejected credential refresh keeps the binding and never displays raw server errors") {
    Fixture f;
    cloud_ui_test::refresh_ok = false;
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kCredentialsRejected;
    f.app.RefreshDeviceCloud(); cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "设备凭据被拒绝");
    RODAK_CHECK_EQ(f.app.cloud_pairing_error_, "设备凭据被拒绝");
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.cloud_unbind_button_, LV_OBJ_FLAG_HIDDEN));
    RODAK_CHECK_FALSE(f.app.cloud_refresh_guard_->refresh_in_progress.load());
    RODAK_CHECK_EQ(f.bound_notifications, 0U);
    cloud_ui_test::refresh_ok = true;
    cloud_ui_test::config.has_aiot_config = true;
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
    f.app.RefreshDeviceCloud(); cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "已连接");
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_pairing_button_label_)), "详情");
}

RODAK_TEST("Settings destruction ignores delayed UI callback while background bound transition still runs") {
    Fixture f;
    f.app.RefreshDeviceCloud();
    f.app.OnDestroy(); f.destroyed = true;
    cloud_ui_test::config.has_aiot_config = true;
    cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(f.inbox_bound_resets, 1U);
    RODAK_CHECK_EQ(f.bound_notifications, 1U);
    RODAK_CHECK_EQ(cloud_ui_test::unbinds, 0U);
    RODAK_CHECK_FALSE(f.coordinator.IsOperationInProgress());
}

RODAK_TEST("A stale refresh generation ignores UI update while background transition still runs") {
    Fixture f;
    f.app.RefreshDeviceCloud();
    f.app.cloud_refresh_guard_->refresh_generation.fetch_add(1);
    cloud_ui_test::config.has_aiot_config = true;
    cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(f.bound_notifications, 1U);
    RODAK_CHECK(f.app.cloud_refresh_guard_->refresh_in_progress.load());
    RODAK_CHECK_FALSE(f.coordinator.IsOperationInProgress());
}

RODAK_TEST("Settings refresh task allocation failure immediately leaves retry available") {
    Fixture f;
    cloud_ui_test::state = {rodakos::CloudDiagnosticCode::kCredentialsRejected, 100, 17};
    cloud_ui_test::task_create_ok = false;
    f.app.RefreshDeviceCloud(); Pump();
    RODAK_CHECK_FALSE(f.app.cloud_refresh_guard_->refresh_in_progress.load());
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.cloud_pairing_button_, LV_STATE_DISABLED));
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.cloud_pairing_button_, LV_OBJ_FLAG_HIDDEN));
    f.app.UpdateDeviceCloudPage();
    f.app.ShowPage(SettingsPage::kMain);
    lv_test_wait(4050);
    f.app.ShowPage(SettingsPage::kDeviceCloud); Pump();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "无法开始连接");
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_guide_label_)), "请稍后点「重试」。");
    RODAK_CHECK_EQ(cloud_ui_test::refreshes, 0U);
    RODAK_CHECK_EQ(cloud_ui_test::unbinds, 0U);
    RODAK_CHECK(cloud_ui_test::state.code == rodakos::CloudDiagnosticCode::kCredentialsRejected);
    RODAK_CHECK_EQ(cloud_ui_test::state.revision, 17U);
    RODAK_CHECK(cloud_ui_test::config.aiot_registered && cloud_ui_test::config.aiot_activated);
    RODAK_CHECK(f.app.OnThemeChanged(f.context));
    f.app.ShowPage(SettingsPage::kDeviceCloud); Pump();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "无法开始连接");
    cloud_ui_test::task_create_ok = true;
    f.app.RefreshDeviceCloud();
    f.app.RefreshDeviceCloud();
    RODAK_CHECK(f.app.cloud_refresh_guard_->refresh_failure.load() == SettingsCloudRefreshFailure::kNone);
    cloud_ui_test::config.has_aiot_config = true;
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
    cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::refreshes, 1U);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "已连接");
}

RODAK_TEST("Lost refresh callback is recovered by the UI timer and a later retry can complete") {
    Fixture f;
    f.app.RefreshDeviceCloud();
    cloud_ui_test::config.has_aiot_config = true;
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
    cloud_ui_test::ui_lock_available = false;
    cloud_ui_test::RunTask();
    cloud_ui_test::ui_lock_available = true;
    lv_test_wait(2050); Pump();
    RODAK_CHECK_FALSE(f.app.cloud_refresh_guard_->refresh_in_progress.load());
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.cloud_pairing_button_, LV_STATE_DISABLED));
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.cloud_pairing_button_, LV_OBJ_FLAG_HIDDEN));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "未收到连接结果");
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_guide_label_)), "请稍后点「重试」。");
    RODAK_CHECK(cloud_ui_test::state.code == rodakos::CloudDiagnosticCode::kReady);
    // Background transition ran even though LVGL lock timed out and UI callback was lost.
    RODAK_CHECK_EQ(f.bound_notifications, 1U);
    RODAK_CHECK_EQ(f.inbox_bound_resets, 1U);
    lv_test_wait(4050); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::refreshes, 1U);
    // Retrying for the same already-bound identity reconnects MQTT without wiping Inbox again.
    cloud_ui_test::next_refresh_transition = {
        rodakos::CloudBindingTransitionKind::kBoundSameIdentityRefresh, 2u, 0u};
    f.app.RefreshDeviceCloud(); cloud_ui_test::RunTask(); Pump();
    RODAK_CHECK_EQ(f.bound_notifications, 2U);
    RODAK_CHECK_EQ(f.inbox_bound_resets, 1U);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_pairing_button_label_)), "详情");
}

RODAK_TEST("A rejected UI completion remains distinct from an older rejected credential diagnosis") {
    Fixture f;
    cloud_ui_test::state = {rodakos::CloudDiagnosticCode::kCredentialsRejected, 100, 29};
    cloud_ui_test::refresh_ok = false;
    f.app.RefreshDeviceCloud();
    cloud_ui_test::reject_next_async_call = true;
    cloud_ui_test::RunTask();
    lv_test_wait(2050); Pump();
    f.app.ShowPage(SettingsPage::kMain);
    f.app.ShowPage(SettingsPage::kDeviceCloud); Pump();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app.cloud_status_label_)), "未收到连接结果");
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.cloud_pairing_button_, LV_STATE_DISABLED));
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app.cloud_pairing_button_, LV_OBJ_FLAG_HIDDEN));
    lv_test_wait(4050); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::refreshes, 1U);
    RODAK_CHECK_EQ(cloud_ui_test::unbinds, 0U);
    RODAK_CHECK(cloud_ui_test::state.code == rodakos::CloudDiagnosticCode::kCredentialsRejected);
    RODAK_CHECK_EQ(cloud_ui_test::state.revision, 29U);
    RODAK_CHECK(cloud_ui_test::config.aiot_registered && cloud_ui_test::config.aiot_activated);
}

RODAK_TEST("A stale worker delivery failure cannot replace the current UI failure or clear busy") {
    Fixture f;
    f.app.RefreshDeviceCloud();
    f.app.cloud_refresh_guard_->refresh_generation.fetch_add(1);
    f.app.cloud_refresh_guard_->refresh_failure.store(SettingsCloudRefreshFailure::kTaskStart);
    cloud_ui_test::ui_lock_available = false;
    cloud_ui_test::RunTask();
    cloud_ui_test::ui_lock_available = true;
    RODAK_CHECK(f.app.cloud_refresh_guard_->refresh_in_progress.load());
    RODAK_CHECK(f.app.cloud_refresh_guard_->refresh_failure.load() == SettingsCloudRefreshFailure::kTaskStart);
    RODAK_CHECK_EQ(f.bound_notifications, 0U);
}

RODAK_TEST("A page requested by another app opens first and back returns to that app") {
    cloud_ui_test::Reset();
    cloud_ui_test::task_create_ok = true;
    cloud_ui_test::ui_lock_available = true;
    // Bound and ready, so the 连接服务 page does not start its pairing poll.
    cloud_ui_test::config.aiot_registered = true;
    cloud_ui_test::config.aiot_activated = true;
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    rodakos::DeviceCloudConfigService cloud;
    WiFiAdapter wifi;
    services.SetDeviceCloud(&cloud); services.SetWiFi(&wifi);
    ui.SetThemeName("dark");
    {
        SettingsApp app;
        navigation.requested_page = "cloud";
        RODAK_CHECK(app.OnCreate(context)); Pump();
        RODAK_CHECK(app.current_page_ == SettingsPage::kDeviceCloud);
        // The page is built inside OnCreate, before any layout pass; it must still get the
        // body's 320x200 box, not 0x0 (which showed a blank page on the device).
        lv_area_t body;
        lv_obj_get_coords(app.device_cloud_body_, &body);
        RODAK_CHECK_EQ(lv_area_get_width(&body), 320);
        RODAK_CHECK_EQ(lv_area_get_height(&body), 200);
        RODAK_CHECK_EQ(body.y1, 40);
        RODAK_CHECK_FALSE(lv_obj_has_flag(app.device_cloud_body_, LV_OBJ_FLAG_HIDDEN));
        lv_area_t card;
        lv_obj_get_coords(app.cloud_status_card_, &card);
        RODAK_CHECK(lv_area_get_width(&card) > 200);
        RODAK_CHECK(card.y1 >= 40 && card.y2 < 240);
        RODAK_CHECK(navigation.requested_page.empty());
        RODAK_CHECK(app.OnBackRequested());
        Pump();
        RODAK_CHECK_EQ(navigation.caller_count, 1);
        RODAK_CHECK_EQ(navigation.launches.size(), 0U);
        app.OnDestroy();
    }
    {
        // Opened normally: back from a sub-page returns to the Settings list, not to a caller.
        SettingsApp app;
        RODAK_CHECK(app.OnCreate(context)); Pump();
        RODAK_CHECK(app.current_page_ == SettingsPage::kMain);
        app.ShowPage(SettingsPage::kDeviceCloud); Pump();
        RODAK_CHECK(app.OnBackRequested());
        Pump();
        RODAK_CHECK(app.current_page_ == SettingsPage::kMain);
        RODAK_CHECK_EQ(navigation.caller_count, 1);
        app.OnDestroy();
    }
    {
        // Destroyed before the deferred return runs: nothing navigates afterwards.
        SettingsApp app;
        navigation.requested_page = "cloud";
        RODAK_CHECK(app.OnCreate(context)); Pump();
        RODAK_CHECK(app.OnBackRequested());
        app.OnDestroy();
        Pump();
        RODAK_CHECK_EQ(navigation.caller_count, 1);
    }
    cloud_ui_test::RunTask();
    lv_test_wait(1850); Pump(); lv_obj_clean(lv_screen_active());
}

RODAK_TEST("Unbind completes six-step system teardown off UI thread even if Settings exits or cleanup fails") {
    Fixture f;
    f.app.UnbindDeviceCloud();
    // Leaving and re-entering Settings while unbind is in flight cannot spawn a second task.
    f.app.OnDestroy();
    f.destroyed = true;
    {
        SettingsApp reopened;
        RODAK_CHECK(reopened.OnCreate(f.context)); Pump();
        reopened.ShowPage(SettingsPage::kDeviceCloud); Pump();
        reopened.UnbindDeviceCloud();
        reopened.OnDestroy();
    }
    // Simulate server-acknowledged unbind whose local cleanup returned false.
    cloud_ui_test::unbind_ok = false;
    cloud_ui_test::next_unbind_transition = {
        rodakos::CloudBindingTransitionKind::kUnbound, 5u, 2u};
    cloud_ui_test::ui_lock_available = false;
    cloud_ui_test::RunTask();
    cloud_ui_test::ui_lock_available = true;
    Pump();

    RODAK_CHECK_EQ(cloud_ui_test::unbinds, 1U);
    RODAK_CHECK_FALSE(f.coordinator.IsOperationInProgress());
    const std::vector<std::string> expected = {
        "inbox", "appearance", "camera", "display", "voice", "mqtt",
    };
    RODAK_CHECK(f.unbind_steps == expected);
}

RODAK_TEST("Cloud summary worker frees its config before deleting itself and redraw never clears it") {
    Fixture f;
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("settings_sum"), 1U);
    RODAK_CHECK_EQ(cloud_ui_test::tasks_returned.load(), 0U);
    // The first summary was delivered: 已连接 needs a ready diagnosis, this fixture's is expired.
    RODAK_CHECK_EQ(Text(f.app.home_cloud_value_), "需要处理");
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);

    // Redrawing the cached value while a read is in flight must not end that read.
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
    f.app.ShowPage(SettingsPage::kMain); Pump();
    const uint32_t in_flight = f.app.cloud_refresh_guard_->summary_request.load();
    RODAK_CHECK(in_flight != 0);
    f.app.UpdateMainPageStatus();
    f.app.PaintCloudSummary();
    f.app.UpdateMainPageStatus();
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), in_flight);
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("settings_sum"), 2U);
    RODAK_CHECK_EQ(Text(f.app.home_cloud_value_), "需要处理");
    cloud_ui_test::RunTask("settings_sum"); Pump();
    RODAK_CHECK_EQ(Text(f.app.home_cloud_value_), "已连接");
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);
    // Task deletion leaves through vTaskDelete without unwinding, so LSan sees any config left in
    // the task function's frame; ASan runs confirm none is.
    RODAK_CHECK_EQ(cloud_ui_test::tasks_returned.load(), 0U);
}

RODAK_TEST("Cloud summary task, payload, config and delivery failures each leave the row refreshable") {
    Fixture f;
    f.app.ShowPage(SettingsPage::kMain); Pump();
    cloud_ui_test::RunTask("settings_sum"); Pump();

    cloud_ui_test::task_create_ok = false;
    f.app.UpdateMainPageStatus();
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);
    cloud_ui_test::task_create_ok = true;

    cloud_ui_test::fail_nothrow_new_after = 0;
    f.app.UpdateMainPageStatus();
    cloud_ui_test::fail_nothrow_new_after = -1;
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);
    RODAK_CHECK_EQ(cloud_ui_test::PendingTasks(), 0U);

    // The worker cannot allocate its config: the row shows nothing rather than a stale guess.
    cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
    f.app.UpdateMainPageStatus();
    cloud_ui_test::fail_nothrow_new_after = 0;
    cloud_ui_test::RunTask("settings_sum");
    cloud_ui_test::fail_nothrow_new_after = -1;
    Pump();
    RODAK_CHECK_EQ(Text(f.app.home_cloud_value_), "");
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);

    f.app.UpdateMainPageStatus();
    cloud_ui_test::reject_next_async_call = true;
    cloud_ui_test::RunTask("settings_sum"); Pump();
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);

    f.app.UpdateMainPageStatus();
    cloud_ui_test::ui_lock_available = false;
    cloud_ui_test::RunTask("settings_sum");
    cloud_ui_test::ui_lock_available = true;
    Pump();
    RODAK_CHECK_EQ(f.app.cloud_refresh_guard_->summary_request.load(), 0U);

    f.app.UpdateMainPageStatus();
    cloud_ui_test::RunTask("settings_sum"); Pump();
    RODAK_CHECK_EQ(Text(f.app.home_cloud_value_), "已连接");
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("settings_sum"), 6U);
}

RODAK_TEST("A cloud summary from a destroyed Settings neither paints nor ends the next session's read") {
    Fixture f;
    f.app.ShowPage(SettingsPage::kMain); Pump();
    auto old_guard = f.app.cloud_refresh_guard_;
    RODAK_CHECK(old_guard->summary_request.load() != 0);
    f.app.OnDestroy(); f.destroyed = true;
    {
        SettingsApp reopened;
        RODAK_CHECK(reopened.OnCreate(f.context)); Pump();
        RODAK_CHECK(reopened.cloud_refresh_guard_ != old_guard);
        const uint32_t current = reopened.cloud_refresh_guard_->summary_request.load();
        RODAK_CHECK(current != 0);
        // The old worker finishes first; it may only end the request of the guard it carries.
        cloud_ui_test::state.code = rodakos::CloudDiagnosticCode::kReady;
        std::thread old_worker = cloud_ui_test::StartTask("settings_sum");
        old_worker.join();
        Pump();
        RODAK_CHECK_EQ(old_guard->summary_request.load(), 0U);
        RODAK_CHECK_EQ(reopened.cloud_refresh_guard_->summary_request.load(), current);
        RODAK_CHECK_EQ(Text(reopened.home_cloud_value_), "");
        cloud_ui_test::RunTask("settings_sum"); Pump();
        RODAK_CHECK_EQ(Text(reopened.home_cloud_value_), "已连接");
        reopened.OnDestroy();
    }
}

RODAK_TEST("USB probe: cancel A then open B while A's mount blocks starts one worker and resamples for B") {
    Fixture f;
    f.app.ShowPage(SettingsPage::kMain); Pump();
    cloud_ui_test::RunTask("settings_sum"); Pump();
    f.files.Block();
    f.files.SetReady(false);
    f.app.ShowUsbDiskDialog(); Pump();
    const uint32_t a = f.app.usb_disk_probe_generation_;
    RODAK_CHECK(a != 0);
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.CloseUsbDiskDialog();
        f.app.ShowUsbDiskDialog();
        Pump();
    }
    const uint32_t b = f.app.usb_disk_probe_generation_;
    RODAK_CHECK(b != 0 && b != a);
    // The worker still running A serves B: no second 4 KiB task.
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    RODAK_CHECK_EQ(cloud_ui_test::PendingTasks(), 0U);
    // A's sample (card missing) is dropped; the worker samples again for B, which finds the card.
    f.files.Release(1);
    RODAK_CHECK(f.files.WaitEntered(2));
    {
        PhoneUiLock lock(f.ui);
        RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
        RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    }
    f.files.SetReady(true);
    f.files.Release(1);
    worker.Join();
    LockedPump(f.ui);
    RODAK_CHECK_EQ(f.files.entered(), 2U);
    RODAK_CHECK_EQ(f.files.max_active(), 1U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    RODAK_CHECK(f.app.usb_disk_sd_ready_);
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, 0U);
    // Opening again after the worker exited starts a fresh one.
    f.app.CloseUsbDiskDialog();
    f.app.ShowUsbDiskDialog();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 2U);
    f.files.Unblock();
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
}

RODAK_TEST("USB probe: leaving and re-entering Settings mid-probe reuses the worker and reaches only the new dialog") {
    Fixture f;
    f.app.ShowPage(SettingsPage::kMain); Pump();
    cloud_ui_test::RunTask("settings_sum"); Pump();
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.OnDestroy();
    }
    f.destroyed = true;
    {
        // A new instance may sit at a different (or reused) address; generations still separate them.
        auto reopened = std::make_unique<SettingsApp>();
        {
            PhoneUiLock lock(f.ui);
            RODAK_CHECK(reopened->OnCreate(f.context));
            reopened->ShowUsbDiskDialog();
            Pump();
        }
        RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
        f.files.Release(2);
        worker.Join();
        LockedPump(f.ui);
        cloud_ui_test::RunTask("settings_sum"); Pump();
        RODAK_CHECK_EQ(f.files.entered(), 2U);
        RODAK_CHECK_EQ(f.files.max_active(), 1U);
        RODAK_CHECK_EQ(Text(reopened->usb_disk_sd_label_), kSdReady);
        RODAK_CHECK(reopened->usb_disk_sd_ready_);
        reopened->OnDestroy();
    }
}

RODAK_TEST("USB probe: a result for a closed dialog is dropped and the worker exits without a waiter") {
    Fixture f;
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.CloseUsbDiskDialog();
    }
    f.files.Release(1);
    worker.Join();
    Pump();
    RODAK_CHECK_EQ(f.files.entered(), 1U);
    RODAK_CHECK(f.app.usb_disk_dialog_ == nullptr);
    RODAK_CHECK_FALSE(f.app.usb_disk_sd_ready_);
    // A stale generation delivered directly is ignored as well.
    f.files.Unblock();
    f.app.ShowUsbDiskDialog();
    const uint32_t current = f.app.usb_disk_probe_generation_;
    f.app.OnUsbDiskSdProbed(current - 1, true);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
}

RODAK_TEST("USB probe: task creation and delivery failures keep entry disabled and stay retryable") {
    Fixture f;
    cloud_ui_test::task_create_ok = false;
    f.app.ShowUsbDiskDialog(); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdMissing);
    RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_FALSE(f.app.usb_disk_sd_ready_);
    f.app.CloseUsbDiskDialog();
    cloud_ui_test::task_create_ok = true;

    // The worker did not start, so the next dialog must start one rather than wait forever.
    cloud_ui_test::reject_next_async_call = true;
    f.app.ShowUsbDiskDialog(); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    f.app.CloseUsbDiskDialog();

    f.app.ShowUsbDiskDialog(); Pump();
    cloud_ui_test::ui_lock_available = false;
    cloud_ui_test::RunTask("usb_sd_probe");
    cloud_ui_test::ui_lock_available = true;
    Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    f.app.CloseUsbDiskDialog();

    f.app.ShowUsbDiskDialog(); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 3U);
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
}

RODAK_TEST("USB probe: a queued callback for A cannot deliver B's sample after B's delivery is rejected") {
    Fixture f;
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    const uint32_t a = f.app.usb_disk_probe_generation_;
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    uint32_t b = 0;
    size_t idle_timers = 0;
    {
        // This thread is the LVGL task. A's sample is published and the worker queues A's callback
        // as soon as it gets the UI lock; meanwhile the user closes A and opens B.
        PhoneUiLock lock(f.ui);
        idle_timers = TimerCount();
        const unsigned requests = cloud_ui_test::ui_lock_requests.load();
        f.files.Release(1);
        RODAK_CHECK(WaitFor([&] { return cloud_ui_test::ui_lock_requests.load() > requests; }));
        f.app.CloseUsbDiskDialog();
        f.app.ShowUsbDiskDialog();
        b = f.app.usb_disk_probe_generation_;
        RODAK_CHECK(b != 0 && b != a);
    }
    // A's callback is now queued but not run, and the same worker is mounting for B.
    RODAK_CHECK(f.files.WaitEntered(2));
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    {
        PhoneUiLock lock(f.ui);
        RODAK_CHECK_EQ(TimerCount(), idle_timers + 1);
        const unsigned requests = cloud_ui_test::ui_lock_requests.load();
        // B's sample (card present) is published; the worker waits for the UI lock to deliver it.
        f.files.Release(1);
        RODAK_CHECK(WaitFor([&] { return cloud_ui_test::ui_lock_requests.load() > requests; }));
        // A's callback runs first, between B's sample and B's delivery.
        Pump();
        RODAK_CHECK_EQ(TimerCount(), idle_timers);
        RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, b);
        RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
        RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
        // Published under the UI lock, which the worker takes before its lv_async_call.
        cloud_ui_test::reject_next_async_call = true;
    }
    worker.Join();
    LockedPump(f.ui);
    RODAK_CHECK_FALSE(cloud_ui_test::reject_next_async_call);
    RODAK_CHECK_EQ(f.files.entered(), 2U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_FALSE(f.app.usb_disk_sd_ready_);
    RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, b);
    // The lost result stays retryable: the parked worker is reclaimed and the next dialog probes.
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
    f.app.CloseUsbDiskDialog();
    f.app.ShowUsbDiskDialog();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 2U);
    f.files.Unblock();
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
}

RODAK_TEST("USB probe: a dialog opened before the exited worker's stack is freed waits for it, then probes") {
    Fixture f;
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.CloseUsbDiskDialog();
    }
    // The worker drops the stale sample and suspends itself, but stays current on its core, so
    // its 4 KiB stack is not yet free. The host thread ending says nothing about that stack.
    cloud_ui_test::hold_parked_on_core = true;
    f.files.Release(1);
    worker.Join();
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 1U);
    f.app.ShowUsbDiskDialog(); Pump();
    const uint32_t b = f.app.usb_disk_probe_generation_;
    RODAK_CHECK(b != 0);
    Pump(); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    RODAK_CHECK_EQ(cloud_ui_test::PendingTasks(), 0U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    // Cancelling B and opening C in the same window leaves C as the one waiting generation.
    f.app.CloseUsbDiskDialog();
    f.app.ShowUsbDiskDialog(); Pump();
    const uint32_t c = f.app.usb_disk_probe_generation_;
    RODAK_CHECK(c != 0 && c != b);
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
    // Once the old task leaves its core, the reaper frees it and only then starts C's worker.
    cloud_ui_test::SwitchParkedTcbs();
    Pump();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 2U);
    RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
    f.files.Unblock();
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(f.files.entered(), 2U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, 0U);
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
    RODAK_CHECK_EQ(cloud_ui_test::PendingTasks(), 0U);
}

RODAK_TEST("USB probe: re-entering Settings before the exited worker's stack is freed probes for the new instance") {
    Fixture f;
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.OnDestroy();
    }
    f.destroyed = true;
    cloud_ui_test::hold_parked_on_core = true;
    f.files.Release(1);
    worker.Join();
    {
        auto reopened = std::make_unique<SettingsApp>();
        RODAK_CHECK(reopened->OnCreate(f.context));
        cloud_ui_test::RunTask("settings_sum");
        reopened->ShowUsbDiskDialog(); Pump(); Pump();
        RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
        RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 1U);
        RODAK_CHECK_EQ(Text(reopened->usb_disk_sd_label_), kSdChecking);
        cloud_ui_test::SwitchParkedTcbs();
        Pump();
        RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 2U);
        f.files.Unblock();
        cloud_ui_test::RunTask("usb_sd_probe"); Pump();
        RODAK_CHECK_EQ(Text(reopened->usb_disk_sd_label_), kSdReady);
        RODAK_CHECK(reopened->usb_disk_sd_ready_);
        RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
        RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
        reopened->OnDestroy();
    }
}

RODAK_TEST("USB probe: a worker that cannot start after the old stack is freed reports no card and stays retryable") {
    Fixture f;
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.CloseUsbDiskDialog();
    }
    cloud_ui_test::hold_parked_on_core = true;
    f.files.Release(1);
    worker.Join();
    f.app.ShowUsbDiskDialog(); Pump();
    cloud_ui_test::task_create_ok = false;
    cloud_ui_test::SwitchParkedTcbs();
    Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdMissing);
    RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, 0U);
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
    cloud_ui_test::task_create_ok = true;
    f.app.CloseUsbDiskDialog();
    f.app.ShowUsbDiskDialog();
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 2U);
    f.files.Unblock();
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
}

RODAK_TEST("USB probe: B's delivery lands after A's queued callback runs between B's sample and delivery") {
    Fixture f;
    f.files.Block();
    f.files.SetReady(false);
    f.app.ShowUsbDiskDialog(); Pump();
    const uint32_t a = f.app.usb_disk_probe_generation_;
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    uint32_t b = 0;
    size_t idle_timers = 0;
    {
        PhoneUiLock lock(f.ui);
        idle_timers = TimerCount();
        const unsigned requests = cloud_ui_test::ui_lock_requests.load();
        // A samples no card and queues that once it holds the UI lock; the user moves on to B.
        f.files.Release(1);
        RODAK_CHECK(WaitFor([&] { return cloud_ui_test::ui_lock_requests.load() > requests; }));
        f.app.CloseUsbDiskDialog();
        f.app.ShowUsbDiskDialog();
        b = f.app.usb_disk_probe_generation_;
        RODAK_CHECK(b != 0 && b != a);
    }
    RODAK_CHECK(f.files.WaitEntered(2));
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    {
        PhoneUiLock lock(f.ui);
        RODAK_CHECK_EQ(TimerCount(), idle_timers + 1);
        f.files.SetReady(true);
        const unsigned requests = cloud_ui_test::ui_lock_requests.load();
        f.files.Release(1);
        RODAK_CHECK(WaitFor([&] { return cloud_ui_test::ui_lock_requests.load() > requests; }));
        // A's callback runs while B's worker waits to queue its own. It must neither show A's
        // missing card nor take the owner B's callback needs.
        Pump();
        RODAK_CHECK_EQ(TimerCount(), idle_timers);
        RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, b);
        RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
        RODAK_CHECK(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    }
    // B's lv_async_call is accepted this time and its own callback reaches the dialog.
    worker.Join();
    LockedPump(f.ui);
    RODAK_CHECK_EQ(f.files.entered(), 2U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    RODAK_CHECK(f.app.usb_disk_sd_ready_);
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, 0U);
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
    RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
}

RODAK_TEST("USB probe: a reaper on another core sees eSuspended while the worker's old SP is live and keeps its stack") {
    Fixture f;
    f.files.Block();
    f.app.ShowUsbDiskDialog(); Pump();
    // The worker shares the LVGL core, where the reaper runs.
    RODAK_CHECK_EQ(cloud_ui_test::TaskCore("usb_sd_probe"), cloud_ui_test::kLvglCore);
    ProbeWorker worker{f.files, cloud_ui_test::StartTask("usb_sd_probe")};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        f.app.CloseUsbDiskDialog();
    }
    cloud_ui_test::hold_parked_on_core = true;
    f.files.Release(1);
    worker.Join();
    f.app.ShowUsbDiskDialog(); Pump();
    const uint32_t b = f.app.usb_disk_probe_generation_;
    RODAK_CHECK(b != 0);
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
    const TaskHandle_t parked = cloud_ui_test::ParkedTask("usb_sd_probe");
    RODAK_CHECK(parked != nullptr);
    // vTaskSwitchContext on the worker's core has replaced its TCB; the hardware SP has not moved.
    cloud_ui_test::SwitchParkedTcbs();
    {
        cloud_ui_test::ScopedCore other(0);
        RODAK_CHECK_EQ(eTaskGetState(parked), eSuspended);
        RODAK_CHECK(cloud_ui_test::ParkedSpLive("usb_sd_probe"));
        // eSuspended is no proof here: deleting now would free the stack under the live SP.
        RODAK_CHECK(DeleteAborts(parked));
        // Reaper periods that run off the worker's core leave the stack alone and start nothing.
        Pump(); Pump();
        RODAK_CHECK(cloud_ui_test::ParkedSpLive("usb_sd_probe"));
        RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 1U);
        RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 1U);
        RODAK_CHECK_EQ(cloud_ui_test::PendingTasks(), 0U);
        RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, b);
        RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    }
    // The next period runs on the worker's core, which has therefore switched off the old SP.
    Pump();
    RODAK_CHECK_FALSE(cloud_ui_test::ParkedSpLive("usb_sd_probe"));
    RODAK_CHECK(cloud_ui_test::ParkedTask("usb_sd_probe") == nullptr);
    RODAK_CHECK_EQ(cloud_ui_test::TaskCreates("usb_sd_probe"), 2U);
    RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
    RODAK_CHECK_EQ(cloud_ui_test::TaskCore("usb_sd_probe"), cloud_ui_test::kLvglCore);
    f.files.Unblock();
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(f.files.entered(), 2U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    RODAK_CHECK_FALSE(lv_obj_has_state(f.app.usb_disk_enter_button_, LV_STATE_DISABLED));
    RODAK_CHECK_EQ(f.app.usb_disk_probe_generation_, 0U);
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
}

RODAK_TEST("USB probe: the slot drops each dialog's owner outside its lock and keeps none afterwards") {
    Fixture f;
    const auto app_guard = f.app.cloud_refresh_guard_;
    GuardReleases releases;
    // The slot ends up with the only reference, so whatever it does with the owner is its last
    // release, and the deleter reports whether the slot lock was held then.
    const auto open = [&] {
        f.app.cloud_refresh_guard_ = TrackedGuard(f.app, releases);
        f.app.ShowUsbDiskDialog(); Pump();
        f.app.cloud_refresh_guard_.reset();
    };

    // Cancelled before the worker runs.
    open();
    RODAK_CHECK_EQ(releases.released.load(), 0U);
    f.app.CloseUsbDiskDialog();
    RODAK_CHECK_EQ(releases.released.load(), 1U);
    cloud_ui_test::RunTask("usb_sd_probe"); Pump();
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);

    // Delivered: the queued callback takes the owner and releases it after reaching the dialog.
    open();
    cloud_ui_test::RunTask("usb_sd_probe");
    RODAK_CHECK_EQ(releases.released.load(), 1U);
    Pump();
    RODAK_CHECK_EQ(releases.released.load(), 2U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdReady);
    f.app.CloseUsbDiskDialog(); Pump();

    // Delivery rejected: the worker takes the owner back and releases it on its own thread.
    open();
    cloud_ui_test::reject_next_async_call = true;
    cloud_ui_test::RunTask("usb_sd_probe");
    RODAK_CHECK_EQ(releases.released.load(), 3U);
    RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
    f.app.CloseUsbDiskDialog(); Pump();
    RODAK_CHECK_EQ(releases.released.load(), 3U);

    // Replaced: another Settings instance's dialog displaces an owner whose dialog never closed.
    open();
    {
        auto other = std::make_unique<SettingsApp>();
        RODAK_CHECK(other->OnCreate(f.context));
        cloud_ui_test::RunTask("settings_sum"); Pump();
        const auto other_guard = other->cloud_refresh_guard_;
        other->cloud_refresh_guard_ = TrackedGuard(*other, releases);
        other->ShowUsbDiskDialog(); Pump();
        other->cloud_refresh_guard_.reset();
        RODAK_CHECK_EQ(releases.released.load(), 4U);
        cloud_ui_test::RunTask("usb_sd_probe"); Pump();
        RODAK_CHECK_EQ(releases.released.load(), 5U);
        RODAK_CHECK_EQ(Text(other->usb_disk_sd_label_), kSdReady);
        RODAK_CHECK_EQ(Text(f.app.usb_disk_sd_label_), kSdChecking);
        other->cloud_refresh_guard_ = other_guard;
        other->OnDestroy();
    }
    f.app.CloseUsbDiskDialog(); Pump();

    RODAK_CHECK_EQ(releases.released.load(), 5U);
    RODAK_CHECK_EQ(releases.under_slot_lock.load(), 0U);
    RODAK_CHECK_EQ(cloud_ui_test::LiveStacks("usb_sd_probe"), 0U);
    RODAK_CHECK_EQ(cloud_ui_test::MaxLiveStacks("usb_sd_probe"), 1U);
    f.app.cloud_refresh_guard_ = app_guard;
}
